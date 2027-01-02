// An XY pad's surface: the field a finger plays an effect on, with its axes' names, the finger's trail and what the two
// knobs read. XY FX has one (XyFxScreen.cpp), every DECK track another (the same page over the deck's own values, and
// smaller ones on the deck's pages). It works on the values the keys name; the effects come through a view (XyFxView.h).
//
// The one who has it sends it the touches that start on `area`, says in draw() and dirty() whether the effect plays, and
// lets go (release()) when a popup or another page takes the finger.
#pragma once

#include "gui/core/ScreenHost.h"
#include "gui/core/Touch.h"
#include "gui/core/Widget.h"
#include "gui/screens/xyfx/XyFxView.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace gui::screens
{
struct XyKeys
{
    std::string_view view, effect, x, y, touch, mix, hold, xParam, yParam, release, limiter, reverse, marble, gravity;
};
inline constexpr XyKeys kXyFxKeys {kXyFxView,   "xy.effect", "xy.x",       "xy.y",      "xy.touch",
                                   "xy.mix",    "xy.hold",   "xy.xParam",  "xy.yParam", "xy.release",
                                   "xy.limiter", "xy.reverse", "xy.marble", "xy.gravity"};
inline constexpr XyKeys kDeckXyKeys {"deck.xy",         "deck.xy.effect",  "deck.xy.x",       "deck.xy.y",
                                     "deck.xy.touch",   "deck.xy.mix",     "deck.xy.hold",    "deck.xy.xParam",
                                     "deck.xy.yParam",  "deck.xy.release", "deck.xy.limiter", "deck.xy.reverse",
                                     "deck.xy.marble",  "deck.xy.gravity"};

class XyPadSurface
{
public:
    static constexpr float kTapSlop = touch::kTapSlop; // a finger wanders so far without meaning it
    XyPadSurface(ScreenHost* host, const XyKeys& keys, RectF area) noexcept;

    const XyKeys& keys() const noexcept { return keys_; }
    RectF area() const noexcept { return area_; }

    void press(float x, float y, double nowMs, double sampleMs);
    void drag(float x, float y, double nowMs, double sampleMs);
    void release(double liftMs = -1); // without a lift's time nothing is thrown
    bool touching() const noexcept { return touching_; }
    // Whether it plays as far as this side knows: a finger on it, or the last one held.
    bool held() const { return touching_ || (latched_ && get(keys_.hold) >= 0.5f); }

    void draw(DrawList& dl, const UiContext& ctx, bool plays) const;
    bool dirty(double nowMs, bool plays) const;

    // --- its values ---
    float get(std::string_view key) const { return host_->values().get(key, 0); }
    void set(std::string_view key, float v) { host_->values().set(key, 0, v); }
    void toggle(std::string_view key);
    const XyFxView* view() const { return host_->viewAs<XyFxView>(keys_.view); }
    int effect() const;
    const XyFxEffectInfo* info() const;
    int knobX() const;
    int knobY() const;
    std::string_view knobLabel(int k) const;
    // The knob's own text at step fraction v (as the Master FX page shows it); `slot` picks the buffer.
    std::string_view knobText(int k, float v, int slot) const;

private:
    struct TrailPoint
    {
        float x = 0, y = 0;
        double ms = -1;
    };
    static constexpr auto noTrail = static_cast<std::uint64_t>(-1);
    // On a card it has neighbours: its marker is a small one that stays inside, as the marble does everywhere.
    bool small() const noexcept { return area_.h < 320; }
    RectF travel() const noexcept; // of that one's middle: its rim meets the wall at the full range
    void moveTo(float x, float y, double nowMs, double sampleMs);
    void addTrail(float x, float y, double nowMs) const;
    int pulse(double nowMs, bool plays) const;
    std::uint64_t trailTick(double nowMs) const;

    ScreenHost* host_;
    XyKeys keys_;
    RectF area_;
    bool touching_ = false, latched_ = false;
    // A panel sample about every 3 ms can fill the 16 visible dots in half
    // the 85 ms flick window. Keep the finger's own times apart from paint.
    std::array<TrailPoint, 32> stroke_ {};
    std::size_t strokePoints_ = 0;
    mutable std::uint64_t drawnTrailTick_ = noTrail;
    mutable int drawnPulse_ = 0;
    mutable std::array<TrailPoint, 16> trail_ {};
    mutable std::size_t trailAt_ = 0;
    mutable double lastMoveMs_ = -1e9;
    mutable float drawnX_ = -1.0f, drawnY_ = -1.0f;
    mutable std::array<std::array<char, 32>, 2> text_ {};
};
} // namespace gui::screens
