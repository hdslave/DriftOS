// Lamp rules (ported from v1 io/controllers/LampRules.cpp). See LampRules.h.
#include "surface/LampRules.h"

#include "hal/Input.h"

#include <algorithm>
#include <cmath>

namespace surface
{
namespace
{
using hal::Control;

constexpr int brightnessScale(LampBrightness b) noexcept // UI-159, out of 255
{
    switch (b)
    {
    case LampBrightness::Normal: return 255;
    case LampBrightness::Dimmed1: return 128;
    case LampBrightness::Dimmed2: return 84;
    case LampBrightness::Dimmed3: return 64;
    }
    return 255;
}

std::uint32_t blend(std::uint32_t from, std::uint32_t to, double t) noexcept // t 0 = from, 1 = to
{
    std::uint32_t out = 0;
    for (int shift = 0; shift <= 16; shift += 8) // lint-ok: the RGB byte shifts
    {
        const double a = (from >> shift) & 0xFF, b = (to >> shift) & 0xFF;
        out |= static_cast<std::uint32_t>(std::lround(a + (b - a) * t)) << shift;
    }
    return out;
}

bool blinkOn(double nowMs, double sinceMs, double hz) noexcept
{
    const double periodMs = 1000.0 / hz;
    return std::fmod(std::max(0.0, nowMs - sinceMs), periodMs) < periodMs * 0.5;
}

double pulse(double nowMs) noexcept // 0 … 1 … 0 over kPulseMs, the same phase for every lamp
{
    constexpr double kTwoPi = 6.283185307179586;
    return 0.5 - 0.5 * std::cos(kTwoPi * std::fmod(std::max(0.0, nowMs), kPulseMs) / kPulseMs);
}

bool animating(const LampState& s, double nowMs) noexcept
{
    if (s.mode == LampMode::Flash && nowMs - s.sinceMs < kFlashMs)
        return true;
    const auto mode = s.mode == LampMode::Flash ? s.settle : s.mode;
    return s.rgb != 0 && (mode == LampMode::BlinkSlow || mode == LampMode::BlinkFast ||
                         (mode == LampMode::Pulse && s.level < 255));
}

int steadyLevel(const LampState& s, double nowMs) noexcept // every state but Flash, unscaled
{
    switch (s.mode)
    {
    case LampMode::Off: return 0;
    case LampMode::On: return 255;
    case LampMode::Dim: return kDimLevel;
    case LampMode::Faint: return kFaintLevel;
    case LampMode::Level: return s.level;
    case LampMode::Pulse: return static_cast<int>(std::lround(s.level + (255 - s.level) * pulse(nowMs)));
    case LampMode::BlinkSlow:
        return blinkOn(nowMs, s.sinceMs, kBlinkSlowHz) ? 255 : s.settle == LampMode::Dim ? kDimLevel : 0;
    case LampMode::BlinkFast: return blinkOn(nowMs, s.sinceMs, kBlinkFastHz) ? 255 : 0;
    case LampMode::Flash: break;
    }
    return 255;
}

// The light of a lamp at `level`, unscaled. A colour without a dim light of its own is just that level of it.
LampOutput lightAt(const LampState& s, int level) noexcept
{
    if (s.dimRgb == 0)
        return {s.rgb, static_cast<std::uint8_t>(level)};
    if (level <= kDimLevel)
        return {s.dimRgb, static_cast<std::uint8_t>(std::min(255, (level * 255 + kOwnDimLevel / 2) / kOwnDimLevel))};
    return {blend(s.dimRgb, s.rgb, static_cast<double>(level - kDimLevel) / (255 - kDimLevel)), 255};
}

LampState on(std::uint32_t rgb) noexcept { return {LampMode::On, rgb, 0}; }
LampState dim(std::uint32_t rgb) noexcept { return {LampMode::Dim, rgb, 0}; }
LampState faint(std::uint32_t rgb) noexcept { return {LampMode::Faint, rgb, 0}; }
LampState in(LampState s, LedColour c) noexcept // the state in a PAD COLOR
{
    s.rgb = c.rgb;
    s.dimRgb = c.dim;
    return s;
}
LampState lit(bool b, std::uint32_t rgb) noexcept { return b ? on(rgb) : LampState {}; }

constexpr Control kModeKeys[] = {Control::PadModeTrack, Control::PadModeMute, Control::PadModeSlice, Control::PadModeScale};
constexpr Control kBarLamps[] = {Control::BarPosition1, Control::BarPosition2, Control::BarPosition3,
                                 Control::BarPosition4, Control::Bar1, Control::Bar2, Control::Bar3, Control::Bar4};
constexpr int kStripLeds = 8;
} // namespace

LampOutput resolve(const LampState& s, double nowMs, LampBrightness b) noexcept
{
    LampOutput light;
    LampMode shape = s.mode; // Faint keeps at least 1 under the brightness preference
    if (s.mode == LampMode::Flash)
    {
        // Full white at the hit, eased back to the settle state: (1 − t)⁴ of the hit's light is left.
        const double t = std::clamp((nowMs - s.sinceMs) / kFlashMs, 0.0, 1.0);
        const double e = (1.0 - t) * (1.0 - t) * (1.0 - t) * (1.0 - t);
        LampState base = s;
        base.mode = s.settle == LampMode::Flash ? LampMode::On : s.settle;
        base.settle = LampMode::On;
        const auto settled = s.rgb == 0 ? LampOutput {} : lightAt(base, steadyLevel(base, nowMs));
        light.rgb = blend(settled.rgb, lampcolour::white, e);
        light.level = static_cast<std::uint8_t>(std::lround(settled.level + (255 - settled.level) * e));
        shape = e > 0.0 ? LampMode::On : base.mode;
    }
    else
        light = lightAt(s, steadyLevel(s, nowMs));
    int level = light.rgb == 0 ? 0 : light.level;
    level = shape == LampMode::Faint && level > 0 ? std::max(1, level * brightnessScale(b) / 255)
                                                   : level * brightnessScale(b) / 255;
    return {level == 0 ? 0u : light.rgb, static_cast<std::uint8_t>(level)};
}

bool apply(const LampFrame& frame, double nowMs, LampBrightness b, hal::Panel& panel)
{
    bool active = false;
    for (std::size_t i = 0; i < hal::kControlCount; ++i)
    {
        const auto c = static_cast<Control>(i);
        if (hal::info(c).lamp == hal::LampKind::None)
            continue;
        const auto& state = frame.lamps[i];
        active = active || animating(state, nowMs);
        const auto out = resolve(state, nowMs, b);
        panel.setLamp(c, hal::Rgb {static_cast<std::uint8_t>(out.rgb >> 16), static_cast<std::uint8_t>(out.rgb >> 8),
                                   static_cast<std::uint8_t>(out.rgb)},
                      out.level);
    }
    panel.commitLamps();
    return active;
}

void modeLamps(const ModeLamps& m, LampFrame& f) noexcept
{
    for (int i = 0; i < 4; ++i)
        f[kModeKeys[i]] = lit(static_cast<int>(m.padMode) == i + 1, lampcolour::white);
    if (m.muteHeldSinceMs >= 0) // MUTE held: solo, the key blinks fast
        f[Control::PadModeMute] = {LampMode::BlinkFast, lampcolour::white, m.muteHeldSinceMs};
    // REC and STOP keep a dim light while they are off, so they can be found in the dark.
    const LampState recBlink {LampMode::BlinkSlow, lampcolour::red, 0, 255, LampMode::Dim};
    const LampState playBlink {LampMode::BlinkSlow, lampcolour::green, 0};
    f[Control::Rec] = m.recWaiting ? recBlink : m.recArmed ? on(lampcolour::red) : dim(lampcolour::red);
    f[Control::Play] = m.paused ? playBlink : lit(m.playing, lampcolour::green);
    f[Control::Stop] =
        m.playing || m.paused || m.recWaiting ? dim(lampcolour::white) : on(lampcolour::white); // stopped
    f[Control::Scene] = lit(m.sceneMode, lampcolour::white);
    f[Control::Pattern] = lit(m.patternMode, lampcolour::white);
    f[Control::StripHold] = lit(m.hold, lampcolour::white);
    f[Control::AfsActive] = lit(m.afsActive, lampcolour::red);
    f[Control::AfsOver] = lit(m.over, lampcolour::amber);
    const Control modes[] = {Control::StripModePitch, Control::StripModeRepeat, Control::StripModeUser1,
                             Control::StripModeUser2};
    for (int i = 0; i < 4; ++i)
        f[modes[i]] = lit(static_cast<int>(m.stripMode) == i, lampcolour::white);
    if (m.stripMode == StripMode::Scratch)
        f[Control::StripModePitch] = {LampMode::BlinkFast, lampcolour::white, 0};
}

void stripLamps(std::uint8_t mask, LampFrame& f) noexcept
{
    for (int i = 0; i < kStripLeds; ++i)
        f[static_cast<Control>(static_cast<int>(Control::StripLed1) + i)] = lit((mask >> i & 1u) != 0, lampcolour::white);
}

namespace
{
LampState ladder(LampPadMode mode, const PadLamp& p) noexcept
{
    // SLICE: a pad without a slice is dark; SCALE shows the selected track's layout whatever it holds. An empty track
    // lights like any other, so its mute shows on the pad too.
    if (mode == LampPadMode::Slice && ! p.inSlices)
        return {};
    // Silent, no hit flash. Muted: off, unless MUTE LED BRIGHTNESS gives it a steady level (selected or hit alike) and
    // no track is soloed; silenced only by another track's solo: the smallest light. Under a solo a muted pad stays
    // dark whatever the setting, or FAINT would make a mute toggle there change neither the light nor the sound.
    if (p.muted && (p.mutedLevel == 0 || p.anySolo))
        return {};
    if (p.muted && p.mutedLevel <= kFaintLevel) // FAINT: the light of a pad a solo silences
        return faint(p.rgb);
    if (p.muted)
        return {LampMode::Level, p.rgb, 0, p.mutedLevel};
    if (p.anySolo && ! p.soloed)
        return faint(p.rgb);
    LampState base;
    switch (mode)
    {
    case LampPadMode::Play:
    case LampPadMode::Track:
    case LampPadMode::Mute:
    case LampPadMode::Solo: base = p.selected ? on(p.rgb) : dim(p.rgb); break;
    case LampPadMode::Slice: base = dim(p.rgb); break;
    case LampPadMode::Scale: base = p.root ? on(p.rgb) : dim(p.rgb); break;
    }
    const bool tracks = mode != LampPadMode::Slice && mode != LampPadMode::Scale;
    if (tracks && p.soloed)
        base = {LampMode::Pulse, p.rgb, 0, base.mode == LampMode::On ? kPulseSelectedLevel : kDimLevel};
    if (p.lastHitMs > -1e11 && (p.hasContent || ! tracks)) // an empty track's pad plays nothing: no flash
        return {LampMode::Flash, p.rgb, p.lastHitMs, base.mode == LampMode::Pulse ? base.level : std::uint8_t {255},
                base.mode};
    return base;
}
} // namespace

LampState padLamp(LampPadMode mode, const PadLamp& p) noexcept
{
    auto s = ladder(mode, p);
    if (s.mode != LampMode::Off)
        s.dimRgb = p.dimRgb;
    return s;
}

void TrigFlashes::observe(std::span<const std::uint16_t, base::kTracks> hits, std::uint64_t blocks,
                          double nowMs) noexcept
{
    if (! seen_ || blocks < blocks_)
    {
        std::copy(hits.begin(), hits.end(), hits_.begin());
        atMs_.fill(-1e12);
        seen_ = true;
    }
    blocks_ = blocks;
    for (std::size_t t = 0; t < hits_.size(); ++t)
        if (hits[t] != hits_[t])
        {
            hits_[t] = hits[t];
            atMs_[t] = nowMs;
        }
}

double TrigFlashes::trigMs(int track, double nowMs) const noexcept
{
    const double at = seen_ ? atMs_[static_cast<std::size_t>(track & (base::kTracks - 1))] : -1e12;
    return nowMs - at < kFlashMs ? at : -1e12;
}

void sequenceStepLamps(std::span<const std::uint8_t, 16> trig, std::uint16_t locked, std::uint16_t motion,
                       LedColour track, int playStep, LampFrame& f) noexcept
{
    for (std::size_t i = 0; i < trig.size(); ++i)
    {
        const bool locks = (locked >> i & 1u) != 0;
        LampState s;
        switch (trig[i])
        {
        case 1:
        case 2:
            s = in(locks ? LampState {LampMode::Pulse, track.rgb, 0, trig[i] == 1 ? kPulseSelectedLevel : kFaintLevel}
                         : trig[i] == 1 ? on(track.rgb) : dim(track.rgb), track);
            break;
        default:
            if ((motion >> i & 1u) != 0)
                s = dim(lampcolour::white);
            break;
        }
        if (playStep == static_cast<int>(i) + 1)
            s = on(lampcolour::white);
        f[hal::step(static_cast<int>(i) + 1)] = s;
    }
}

void slotStepLamps(std::span<const SlotState, 16> slots, std::span<const LedColour, 16> colours,
                   LampFrame& f) noexcept
{
    for (std::size_t i = 0; i < slots.size(); ++i)
    {
        LampState s;
        switch (slots[i])
        {
        case SlotState::Empty: break;
        case SlotState::Recorded: s = in(dim(colours[i].rgb), colours[i]); break;
        case SlotState::Current: s = on(colours[i].rgb); break;
        case SlotState::Pending: // SCN-022: 2 Hz, the SCENE MANAGER's rate
            s = {LampMode::BlinkSlow, colours[i].rgb, 0};
            break;
        case SlotState::Chained: s = dim(lampcolour::white); break;           // a pattern of the chain
        }
        f[hal::step(static_cast<int>(i) + 1)] = s;
    }
}

void lengthModeLamps(LampFrame& f) noexcept
{
    for (int i = 1; i <= base::kPads; ++i)
        f[hal::step(i)] = on(lampcolour::white);
}

void trackLengthLamps(std::uint16_t inLoop, std::uint16_t ends, LedColour track, LampFrame& f) noexcept
{
    for (int k = 0; k < base::kPads; ++k)
        f[hal::step(k + 1)] = (ends >> k & 1u) != 0     ? on(lampcolour::white)
                              : (inLoop >> k & 1u) != 0 ? on(track.rgb)
                                                        : LampState {};
}

void barLamps(int lengthBars, int shownBar, int playingBar, double beatPhase, bool lengthMode, LampFrame& f) noexcept
{
    for (int bar = 1; bar <= base::kBarsPerPattern; ++bar)
    {
        const auto lamp = kBarLamps[bar - 1];
        const auto colour = bar <= 4 ? lampcolour::green : lampcolour::blue;
        const bool active = bar == playingBar ? beatPhase < 0.5 : lengthMode ? bar <= lengthBars : bar == shownBar;
        f[lamp] = lit(active, colour);
    }
}

void stockBarLamps(int lengthBars, int shownBar, int playingBar, double beatPhase, bool lengthMode, LampFrame& f) noexcept
{
    for (int bar = 1; bar <= base::kStockBarsPerPattern; ++bar)
    {
        const auto position = kBarLamps[bar - 1], key = kBarLamps[base::kStockBarsPerPattern + bar - 1];
        f[key] = bar > lengthBars ? LampState {}
                 : lengthMode     ? on(lampcolour::blue)
                 : bar == shownBar ? on(lampcolour::white)
                                   : dim(lampcolour::white);
        f[position] = lit(bar == playingBar && beatPhase < 0.5, lampcolour::green);
    }
}
} // namespace surface
