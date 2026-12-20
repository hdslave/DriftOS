// AMP ENVELOPE (07-ui-design/screens/amp-envelope-lfo.md; UI-230…234; design ids UID-725…). Template rail+content,
// context bar trackContext. EnvelopeEditor over the graph panel. Rail slot 1 selects the modulation destination,
// SETTING (slot 2) opens Attack Curve, Release Curve and Retrigger, and SYNC (slot 3) toggles env.sync. Strip
// VELOCITY, ATTACK, HOLD, RELEASE, TRIGGER MODE, ENV DEST. SHIFT shows the modulation envelope.
// Times come from the model's envSeconds (params/Display.h) (display index 0–127, 128 = INFINITY). The time window auto-fits so the
// release ends at ≈ 85 % on entry / track change; with UTILITY › AMP ENV AUTO ZOOM ON it also re-fits 600 ms after the
// last change (never during a drag: the axis is frozen from touch down to up), animated `base`; OFF (the default) it
// stays and only widens at once when the envelope outgrows it. The rotary moves the active handle A → H → R; push opens
// SETTING; dragging A / H / R horizontally sets ATTACK / HOLD / RELEASE (past the right end = INF), A vertically sets
// VELOCITY.
// UID-726…731: with SYNC the time axis is labelled in note values (UID-728), and a playhead dot rides the envelope of
// the track's last trigger (amp-envelope-lfo.md "Playing"). The graph widget is the complete EnvelopeEditor (no
// separate `EnvelopeGraph` widget).
// 2000 MODE on a SAMPLE track (docs/2000-mode.md; ampenvelope/Mode2000View.h): the graph is the 2000's envelope as a
// hit on the pad plays it (linear attack and decay at the 2000's times, at the track's PITCH, the decay timed from the
// sample's end at HOLD INFINITY = END, the shutdown, the cut where the sample ends). ATTACK and RELEASE are the 2000's
// 0–100 ATTACK and DECAY, HOLD its DECAY MODE (END / START); ATTACK CURVE, RELEASE CURVE and SYNC do not apply. A and D
// set the values whose 2000 envelope puts them nearest the finger. At END with a known sample end, D sits at the
// decay's start. M at the right reads END (drag it left for START).
#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/ampenvelope/AmpStrip.h"
#include "gui/screens/ampenvelope/Mode2000View.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/EnvelopeEditor.h"

#include "params/Display.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
namespace env = ::params::display::ampenv;
using Kind = hal::ControlEvent::Kind;
constexpr double kRefitMs = 600; // amp-envelope-lfo.md: re-fit 600 ms after the last change
constexpr int kRailDestination = 0, kRailSetting = 1, kRailSync = 2;
constexpr std::string_view kStageIds[] = {"env.attack", "env.hold", "env.release"};

class AmpEnvelopeBody final : public Widget, public RailOwner, public StripOwner
{
public:
    explicit AmpEnvelopeBody(const BodyArgs& a) noexcept : host_(a.host) {}
    RectF bounds() const noexcept override { return {16, L::contentTop, 1248, L::contentH}; }

    EnvelopeModel model(double nowMs) const
    {
        EnvelopeModel m;
        if (host_ == nullptr)
            return m;
        auto& sh = *host_;
        const int t = host_->state().selectedTrack;
        const auto get = [&](std::string_view id, float fallback) { return trackParam(sh, id, t, fallback); };
        const int decay = static_cast<int>(std::lround(get("lfo.envelopeDecay", 64)));
        if (sh.state().shift && decay > 0)
        {
            m.modulation = true;
            m.attackS = stageTime(get("lfo.envelopeAttack", 0));
            m.holdInf = false;
            m.holdS = m.attackS + stageTime(get("lfo.envelopeHold", 0));
            m.releaseS = stageTime(static_cast<float>(decay));
            m.velocity = static_cast<int>(std::lround(get("lfo.envelopeDepth", 0)));
        }
        else
        {
            m = shapeOf(get);
            m.gate = trackFlag(sh, "track.triggerMode", t);
        }
        m.colour = padInk(sh, t);
        m.activeHandle = active_;
        m.bpm = static_cast<float>(std::max(20.0, std::strtod(host_->state().bpm.text, nullptr)));
        // Playing: the dot rides the envelope of the track's last trigger as the shell's feeds saw it
        // (EngineFeeds::lastHitMs; a UI frame late at most), until the release ends (or the window, at INFINITY).
        const double hit = std::max(sh.feeds().lastHitMs(t),
                                    sh.state().tracks[static_cast<std::size_t>((t - 1) & (base::kTracks - 1))].lastHitMs);
        const float since = static_cast<float>((nowMs - hit) / 1000.0);
        const auto& trace = m.trace;
        const float end = trace.n > 0 ? (trace.waits ? 1e9f : trace.s[static_cast<std::size_t>(trace.n - 1)])
                          : m.holdInf || m.releaseInf ? 1e9f
                                                      : std::max(m.attackS, m.holdS) + m.releaseS;
        m.playheadS = hit > 0 && since >= 0 && since <= end && since <= window_ ? since : -1;
        playing_ = m.playheadS >= 0;
        // Step hold: the locked shape (UID-166).
        if (! m.modulation && host_->state().stepHeld > 0)
        {
            bool any = false;
            ghost_ = shapeOf(
                [&](std::string_view id, float fallback)
                {
                    if (sh.values().spec(id) == nullptr)
                        return fallback;
                    float v = 0;
                    if (sh.values().lockOf(id, sh.state().trackScope(), sh.state().heldPatternStep(), v))
                    {
                        any = true;
                        return v;
                    }
                    return trackParam(sh, id, t, fallback);
                });
            if (any)
                m.lockGhost = &ghost_;
        }
        // Window: fitted; re-fitted kRefitMs after the last change, animated over motion.base.
        const float values[5] = {m.attackS, m.holdS, m.releaseS, m.holdInf ? 1.0f : (m.releaseInf ? 2.0f : 0.0f),
                                 m.trace.n > 0 ? m.trace.s[static_cast<std::size_t>(m.trace.n - 1)] : -1.0f};
        bool changed = false;
        for (int k = 0; k < 5; ++k)
            if (values[k] != last_[k])
            {
                changed = true;
                last_[k] = values[k];
            }
        if (changed)
        {
            changedAtMs_ = nowMs;
            if (window_ <= 0)
                window_ = from_ = to_ = EnvelopeEditor::fitWindow(m);
        }
        const float fit = EnvelopeEditor::fitWindow(m);
        if (sh.state().trackScope() != fitScope_ || fitModulation_ != m.modulation)
        {
            fitScope_ = sh.state().trackScope();
            fitModulation_ = m.modulation;
            window_ = from_ = to_ = fit;
        }
        // UTILITY › AMP ENV AUTO ZOOM ON (v1's ui.envAutoZoom setting: read when the app's ParamSource knows it)
        if (host_->values().spec("ui.envAutoZoom") != nullptr && host_->values().get("ui.envAutoZoom", 0) >= 0.5f)
        {
            if (drag_ < 0 && fit != to_ && nowMs - changedAtMs_ >= kRefitMs) // never re-fit under a dragging finger
            {
                from_ = window_;
                to_ = fit;
                animFromMs_ = nowMs;
            }
        }
        else if (drag_ < 0 && fit > to_) // OFF (default): the axis stays; it only widens, at once, when outgrown
            window_ = from_ = to_ = fit;
        const float e = theme::ease(theme::progress(nowMs, animFromMs_, host_->state().reduceMotion ? 0 : tk::motionBaseMs));
        window_ = from_ + (to_ - from_) * e;
        m.windowS = window_;
        return m;
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ == nullptr)
            return;
        const auto m = model(ctx.nowMs);
        EnvelopeEditor::draw(dl, ctx, m);
    }

    std::string_view stripTab() const override
    {
        return host_ != nullptr && host_->state().shift && amp::followsAmp(*host_) ? "AMP FOLLOW" : "";
    }
    const ColumnSpec* stripSpec(std::string_view key) const override
    {
        return key == amp::kDestination ? &amp::kDestColumn : nullptr;
    }
    void stripColumn(int column, ParamColumnModel& c) const override
    {
        if (host_ != nullptr)
            amp::column(*host_, column, c);
    }
    bool stripTurn(int, const ColumnSpec& spec, int detents, bool) override
    {
        return host_ != nullptr && amp::turn(*host_, spec, detents);
    }
    void railState(int index, const RailItemSpec&, RailItemState& st) const override
    {
        if (host_ != nullptr && index == kRailDestination)
            st.value = amp::destination(*host_);
        if (host_ != nullptr && index == kRailSync) // 2000 MODE: the knobs are the 2000's values, not times
            st.disabled = amp2000::on(*host_, host_->state().selectedTrack);
    }

    // The rotary moves the active handle. SHIFT + push gives the rail the focus and turning past SYNC
    // returns it here (Shell).
    bool railFocusEnter(int) override { return true; }
    bool railActivate(int index, const RailItemSpec&, float, float) override
    {
        if (host_ == nullptr)
            return false;
        if (index == kRailDestination)
        {
            host_->open(amp::kDestination);
            return true;
        }
        if (index == kRailSync && amp2000::on(*host_, host_->state().selectedTrack))
            return true; // 2000 MODE: SYNC does not apply
        if (index != kRailSetting)
            return false; // SYNC: the shell toggles env.sync
        openSetting();
        return true;
    }

    bool dirty(double nowMs) const override
    {
        return nowMs - changedAtMs_ < kRefitMs + tk::motionBaseMs + 40 || window_ != to_ || playing_;
    }

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        if (host_ == nullptr)
            return false;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            active_ = std::clamp(active_ + (e.value > 0 ? 1 : -1), 0, 2);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            openSetting();
            return true;
        }
        if (! touch::isTouch(e))
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kUp)
        {
            if (drag_ >= 0)
                changedAtMs_ = ctx.nowMs; // the axis re-fits kRefitMs after the finger lifts
            drag_ = -1;
            dragGesture_ = 0;
            return true;
        }
        const auto m = model(ctx.nowMs);
        if (e.value == touch::kDrag && drag_ >= 0)
        {
            // A scene change can replace the track without changing its pad number.
            if (dragScope_ == host_->state().trackScope() && dragModulation_ == m.modulation &&
                host_->state().shift == dragModulation_ && (! dragModulation_ || host_->state().stepHeld == 0))
                dragTo(drag_, x, y, m);
            else
            {
                drag_ = -1;
                dragGesture_ = 0;
            }
            return true;
        }
        if (e.value != touch::kDown)
            return false;
        if (host_->state().shift && (! m.modulation || host_->state().stepHeld > 0))
            return contains(EnvelopeEditor::kPanel, x, y); // read-only follower or a held step (no shape locks)
        for (int h = 0; h < 3; ++h)
        {
            const auto r = EnvelopeEditor::handleRect(m, h);
            constexpr float pad = EnvelopeEditor::kHandleMargin;
            if (contains({r.x - pad, r.y - pad, r.w + 2 * pad, r.h + 2 * pad}, x, y))
            {
                constexpr std::string_view modStages[] = {"lfo.envelopeAttack", "lfo.envelopeHold", "lfo.envelopeDecay"};
                const auto stage = static_cast<std::size_t>(h);
                if (host_->mapParameter(m.modulation ? modStages[stage] : kStageIds[stage], host_->state().trackScope()))
                    return true;
                active_ = drag_ = h;
                dragScope_ = host_->state().trackScope();
                dragModulation_ = m.modulation;
                dragGesture_ = ParamSource::nextGesture();
                from_ = to_ = window_; // freeze the time axis for the whole drag (a re-fit fed back into the value)
                return true;
            }
        }
        return contains(EnvelopeEditor::kPanel, x, y);
    }

private:
    template <typename Get> EnvelopeModel shapeOf(Get get) const
    {
        const auto& state = host_->state();
        const bool m2k = amp2000::on(*host_, state.selectedTrack);
        const auto sample = m2k ? sampleOf(*host_, state.selectedTrack) : SampleView {};
        return shape(get, state, host_->values().stockEnvelopeTiming(state.trackScope()), m2k ? &sample : nullptr);
    }
    // `m2kSample`: 2000 MODE, the track's sample (an empty view when none is loaded); null: DriftOS's envelope.
    template <typename Get>
    static EnvelopeModel shape(Get get, const UiState& st, bool stockTiming, const SampleView* m2kSample)
    {
        EnvelopeModel m;
        const bool sync = get("env.sync", 0) >= 0.5f;
        const double bpm = std::max(20.0, std::strtod(st.bpm.text, nullptr));
        const auto ia = env::clampIndex(env::EnvStage::Attack, get("env.attack", 0));
        const auto ih = env::clampIndex(env::EnvStage::Hold, get("env.hold", 128));
        const auto ir = env::clampIndex(env::EnvStage::Release, get("env.release", 0));
        m.sync = sync;
        m.attackS = env::envSeconds(env::EnvStage::Attack, ia, sync, bpm, stockTiming);
        m.holdInf = env::isInfinite(env::EnvStage::Hold, ih);
        m.releaseInf = env::isInfinite(env::EnvStage::Release, ir);
        m.holdS = m.holdInf ? 0 : env::envSeconds(env::EnvStage::Hold, ih, sync, bpm, stockTiming);
        m.releaseS = m.releaseInf ? 0 : env::envSeconds(env::EnvStage::Release, ir, sync, bpm, stockTiming);
        m.decayS = static_cast<float>(env::decaySeconds(static_cast<int>(std::lround(get("env.decay", 0)))));
        const float sustain = std::clamp(get("env.sustain", 0) / 127.0f, 0.0f, 1.0f);
        m.sustainGain = sustain * sustain;
        m.velocity = static_cast<int>(std::lround(get("env.velocity", 127)));
        m.a = get("env.attackCurve", 0) >= 0.5f ? EnvCurve::Curve : EnvCurve::Linear;
        m.r = get("env.releaseCurve", 0) >= 0.5f ? EnvCurve::Curve : EnvCurve::Linear;
        if (m2kSample != nullptr)
            shape2000(m, plan2000(get, *m2kSample));
        return m;
    }

    // 2000 MODE: the envelope a hit on the pad plays (Mode2000View.h).
    template <typename Get>
    static amp2000::m2k::Plan plan2000(Get get, const SampleView& sample)
    {
        auto setup = amp2000::setupOf(get);
        setup.note = amp2000::noteOf(get, sample);
        return amp2000::m2k::plan(setup);
    }
    static void shape2000(EnvelopeModel& m, const amp2000::m2k::Plan& plan)
    {
        amp2000::traceOf(plan, m.trace);
        m.decayS = 0; // the 2000 has only one decay
        m.velocity = amp2000::controls::value(m.velocity);
        const float level = static_cast<float>(m.velocity) / 100.0f;
        for (int i = 0; i < m.trace.n; ++i)
            m.trace.level[static_cast<std::size_t>(i)] *= level;
        const auto times = amp2000::timesOf(plan);
        m.a = m.r = EnvCurve::Linear;
        m.sync = false;        // SYNC does not apply: the axis in seconds
        m.end2000 = m.holdInf; // HOLD INFINITY is END
        m.releaseInf = false;  // RELEASE INFINITY is the 2000's 5000 ms
        m.attackS = times.attackS;
        if (times.decayStartS >= 0)
        {
            m.holdS = times.decayStartS;
            m.releaseS = times.decayEndS - times.decayStartS;
        }
        else // a loop's END (the decay waits for the release) or a silent note
        {
            m.holdS = times.attackS;
            m.releaseS = static_cast<float>(plan.decayMs) / 1000.0f;
        }
        m.releaseHandleS = m.holdInf && times.decayStartS >= 0 ? times.decayStartS : -1.0f;
        m.silent2000 = amp2000::m2k::tooShort(plan.in.note);
        m.silentText = amp2000::kTooShort;
    }

    // 2000 MODE: the value of the dragged handle's stage whose envelope puts that handle nearest `s` (every 0–100
    // value's plan, as the graph draws it; the same index an encoder writes). M is the DECAY MODE: START inside
    // the plot. `toInfinity` (dragTo: past the plot's right end, but for END's D): INFINITY (HOLD: END).
    float index2000(int h, float s, bool toInfinity, const EnvelopeModel& m) const
    {
        const int t = host_->state().selectedTrack;
        const auto stage = h == 0 ? env::EnvStage::Attack : h == 1 ? env::EnvStage::Hold : env::EnvStage::Release;
        if (toInfinity && env::hasInfinity(stage))
            return h == 1 ? env::kInfinityIndex : env::kMaxFiniteIndex;
        if (h == 1)
            return 0.0f; // START
        auto& sh = *host_;
        const auto get = [&](std::string_view id, float fallback) { return trackParam(sh, id, t, fallback); };
        auto setup = amp2000::setupOf(get);
        setup.note = amp2000::noteOf(get, sampleOf(sh, t));
        int best = 0;
        float bestD = 1e9f;
        for (int value = 0; value <= amp2000::controls::kMaxValue; ++value)
        {
            const int i = amp2000::controls::index(value);
            auto trial = setup;
            (h == 0 ? trial.attackMs : trial.decayMs) = amp2000::m2k::userCurveMs(value);
            const auto plan = amp2000::m2k::plan(trial);
            const auto times = amp2000::timesOf(plan);
            float at = 0;
            if (h == 0)
                at = times.attackS;
            else if (times.decayStartS < 0) // a loop's END: D at the right, the decay counted from the attack's end
                at = times.attackS + static_cast<float>(plan.decayMs) / 1000.0f;
            else
                at = m.releaseHandleS >= 0 ? times.decayStartS : times.decayEndS;
            if (const float d = std::fabs(at - s); d < bestD)
                bestD = d, best = i;
        }
        return static_cast<float>(best);
    }

    // Seconds → the nearest display index of a stage (a drag past the plot's right end = INFINITY).
    static float indexFor(env::EnvStage stage, float seconds, bool sync, double bpm, bool pastEnd,
                          bool stockTiming = false) noexcept
    {
        if (pastEnd && env::hasInfinity(stage))
            return env::kInfinityIndex;
        int best = 0;
        float bestD = 1e9f;
        for (int i = 0; i <= env::kMaxFiniteIndex; ++i)
        {
            const float d = std::fabs(env::envSeconds(stage, static_cast<std::uint8_t>(i), sync, bpm, stockTiming) - seconds);
            if (d < bestD)
                bestD = d, best = i;
        }
        return static_cast<float>(best);
    }

    static float stageTime(float index) noexcept
    {
        return static_cast<float>(env::decaySeconds(static_cast<int>(std::lround(index))));
    }
    static float stageIndex(float duration, int minimum) noexcept
    {
        const double seconds = static_cast<double>(duration);
        // Lower bound on the same time law as the audio stage. DECAY 0 is reserved for AMP follow.
        int lo = minimum, hi = env::kMaxFiniteIndex;
        while (lo < hi)
        {
            const int mid = (lo + hi) / 2;
            if (env::decaySeconds(mid) < seconds)
                lo = mid + 1;
            else
                hi = mid;
        }
        if (lo > minimum && seconds - env::decaySeconds(lo - 1) < env::decaySeconds(lo) - seconds)
            --lo;
        return static_cast<float>(lo);
    }

    void dragTo(int h, float x, float y, const EnvelopeModel& m)
    {
        const int t = host_->state().selectedTrack;
        const double bpm = std::max(20.0, std::strtod(host_->state().bpm.text, nullptr));
        const auto& plot = EnvelopeEditor::kPlot;
        const float s = std::max(0.0f, (x - plot.x) / plot.w * m.windowS);
        if (m.modulation)
        {
            if (h == 0)
                setTrackParam(*host_, "lfo.envelopeAttack", t, stageIndex(s, 0));
            else if (h == 1)
                setTrackParam(*host_, "lfo.envelopeHold", t, stageIndex(s - m.attackS, 0));
            else
                setTrackParam(*host_, "lfo.envelopeDecay", t, stageIndex(s - m.holdS, 1));
            return;
        }
        const bool pastEnd = x > plot.right();
        const bool stockTiming = host_->values().stockEnvelopeTiming(host_->state().trackScope(t));
        if (m.trace.n > 0) // 2000 MODE
        {
            // D in END with the sample's end known sits at the decay's start, which a longer RELEASE moves left
            // (INFINITY, 5000 ms, the furthest): past the right end it takes the latest start, as the search finds.
            const bool toInfinity = pastEnd && (h == 1 || (h == 2 && m.releaseHandleS < 0));
            if (h == 0)
            {
                std::array<ParamSource::ParamEdit, 2> edits {};
                std::size_t count = 0;
                edits[count++] = {"env.attack", index2000(h, s, toInfinity, m)};
                if (y < plot.y + plot.h * 0.9f)
                {
                    const float level = std::clamp((plot.bottom() - y) / plot.h, 0.0f, 1.0f);
                    const int value = static_cast<int>(std::round(level * 100.0f));
                    edits[count++] = {"env.velocity", static_cast<float>(amp2000::controls::index(value))};
                }
                host_->values().setParams(host_->state().trackScope(t), {edits.data(), count}, dragGesture_);
            }
            else
                setTrackParam(*host_, kStageIds[static_cast<std::size_t>(h)], t, index2000(h, s, toInfinity, m));
            return;
        }
        if (h == 0)
        {
            std::array<ParamSource::ParamEdit, 2> edits {};
            std::size_t count = 0;
            edits[count++] = {"env.attack", indexFor(env::EnvStage::Attack, s, m.sync, bpm, false, stockTiming)};
            const float level = std::clamp((plot.bottom() - y) / plot.h, 0.0f, 1.0f);
            if (y < plot.y + plot.h * 0.9f)
                edits[count++] = {"env.velocity", std::round(level * 127)};
            host_->values().setParams(host_->state().trackScope(t), {edits.data(), count}, dragGesture_);
        }
        else if (h == 1)
            setTrackParam(*host_, kStageIds[1], t, indexFor(env::EnvStage::Hold, s, m.sync, bpm, pastEnd, stockTiming));
        else
            setTrackParam(*host_, kStageIds[2], t,
                              indexFor(env::EnvStage::Release, std::max(0.0f, s - std::max(m.attackS, m.holdS)), m.sync,
                                       bpm, pastEnd, stockTiming));
    }

    // SETTING: the popup of Attack Curve, Release Curve and Retrigger (env.attackCurve, env.releaseCurve,
    // env.retrigger) — a popup of the popup stack (ampenvelope/Commands.md).
    void openSetting() { host_->open("env.setting"); }

    ScreenHost* host_;
    int active_ = 1, drag_ = -1;
    int dragScope_ = -1;
    std::uint64_t dragGesture_ = 0;
    bool dragModulation_ = false;
    mutable bool fitModulation_ = false;
    mutable EnvelopeModel ghost_{};
    mutable float last_[5] = {-1, -1, -1, -1, -1};
    mutable double changedAtMs_ = -1e9, animFromMs_ = -1e9;
    mutable float window_ = 0, from_ = 0, to_ = 0;
    mutable int fitScope_ = -1; // scene and track the window was fitted for
    mutable bool playing_ = false;
};

std::unique_ptr<Widget> makeEnvelopeEditor(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<AmpEnvelopeBody>(a);
}

constexpr RailItemSpec kAmpRail[] = {{RailItemSpec::Kind::Option, "ENV DEST", {}, amp::kDestination},
                                     {RailItemSpec::Kind::Button, "SETTING"},
                                     {RailItemSpec::Kind::Toggle, "SYNC", {}, "env.sync"}};
} // namespace

void registerAmpEnvelope(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("EnvelopeEditor", &makeEnvelopeEditor);
    screens.add(ScreenSpec {
        .id = "track.ampEnvelope",
        .title = "AMP ENVELOPE",
        .parent = "track.menu",
        .body = BodyTemplate::RailContent,
        .contextBar = ContextBarKind::TrackContext,
        .rail = kAmpRail,
        .bodyComponent = "EnvelopeEditor",
        .strip = amp::kStrip});
}
} // namespace gui::screens
