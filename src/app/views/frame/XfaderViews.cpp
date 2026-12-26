// XFADER (freesp16; engine/mix/Xfader.h, gui/screens/xfader): the xf.* values and the view "xfader".
//
//   xf.pos                                  the fader 0 (A) … 100 (B), this session only: every start is at A
//   xf.hpA, xf.hpB, xf.autoLen, xf.strip,   preferences (the settings file, text values "xf.*")
//   xf.enabled, xf.resA, xf.resB            (XFADER ON / OFF: OFF leaves every track alone, default ON; each group's
//                                           high-pass resonance 0–100 %)
//   xf.auto                                 1 = AUTO runs (a set starts / stops it; the engine reports its end)
//   xf.engage                               (set only) the XFADER screen opened: the crossfader acts from now on
//
// Until engaged (the screen opened, the fader moved, AUTO, the touch strip as the fader) the engine leaves every
// track alone, so a project plays as it always did; engaged, the fader starts at A (engine/mix/Xfader.h).
//
// Every change reaches the engine as ControlId::Xfade; the whole set again whenever the engine (re)starts. The
// engine's own moves (AUTO, the touch strip) come back through the feed. The groups are the project's, per pattern
// (model::Pattern::xfadeB): the view shows the playing pattern's and toggles a track through
// domain::scenes::setXfadeGroup (one undo step). TOUCH STRIP = XFADE takes the strip from the ribbon.
#include "app/DeckHost.h"
#include "app/EngineHost.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/views/frame/FrameParts.h"
#include "domain/SceneOps.h"
#include "edit/CommandBus.h"
#include "engine/Engine.h"
#include "engine/mix/Xfader.h"
#include "gui/core/ColumnSpec.h"
#include "gui/screens/xfader/XfaderView.h"
#include "model/Project.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>

namespace app::frame
{
namespace
{
using engine::mix::XfField;
using gui::ColumnSpec;

struct Key
{
    std::string_view key;
    XfField field;
    bool saved;
    float def;
};
enum : int
{
    kPos,
    kHpA,
    kHpB,
    kAutoLen,
    kAuto,
    kStrip,
    kEnabled,
    kResA,
    kResB,
    kKeyCount
};
constexpr Key kKeys[kKeyCount] = {{"xf.pos", XfField::Pos, false, 0.0f},   {"xf.hpA", XfField::HpA, true, 0.0f},
                                  {"xf.hpB", XfField::HpB, true, 0.0f},    {"xf.autoLen", XfField::AutoLen, true, 0.0f},
                                  {"xf.auto", XfField::Auto, false, 0.0f}, {"xf.strip", XfField::Strip, true, 0.0f},
                                  {"xf.enabled", XfField::Enable, true, 1.0f}, // XFADER ON / OFF, kept
                                  {"xf.resA", XfField::ResA, true, 0.0f},      {"xf.resB", XfField::ResB, true, 0.0f}};
constexpr double kEchoMs = 150; // a set wins over the feed for this long (the engine answers a period later)

std::size_t sz(int n) noexcept
{
    return static_cast<std::size_t>(n > 0 ? n : 0);
}
int formatPos(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, sz(n), "%ld", std::lround(v));
}
int formatHp(const void*, float v, char* buf, int n) noexcept
{
    const float hz = engine::mix::xfadeHpHz(v);
    if (hz <= 0.0f)
        return std::snprintf(buf, sz(n), "OFF");
    return hz < 1000.0f ? std::snprintf(buf, sz(n), "%ld Hz", std::lround(hz))
                        : std::snprintf(buf, sz(n), "%.1f kHz", static_cast<double>(hz) / 1000.0);
}
int formatAutoLen(const void*, float v, char* buf, int n) noexcept
{
    const int i = std::clamp(static_cast<int>(std::lround(v)), 0, 3);
    return std::snprintf(buf, sz(n), "%d PTN", engine::mix::kXfadeAutoLengths[i]);
}
int formatAuto(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, sz(n), "%s", v >= 0.5f ? "RUN" : "OFF");
}
int formatRes(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, sz(n), "%ld %%", std::lround(v));
}
int formatOnOff(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, sz(n), "%s", v >= 0.5f ? "ON" : "OFF");
}
int formatStrip(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, sz(n), "%s", v >= 0.5f ? "XFADE" : "OFF");
}

ColumnSpec column(std::string_view label, ColumnSpec::Kind kind, float lo, float hi, float coarse, float fine,
                  int (*format)(const void*, float, char*, int) noexcept)
{
    ColumnSpec c;
    c.label = label;
    c.kind = kind;
    c.minValue = lo;
    c.maxValue = hi;
    c.coarseStep = coarse;
    c.fineStep = fine;
    c.format = format;
    return c;
}

class XfValues final : public gui::ParamSource
{
public:
    XfValues(AppContext& ctx, UiRouter& router) : ctx_(ctx), router_(router)
    {
        using K = ColumnSpec::Kind;
        specs_ = {column("XFADE", K::Integer, 0, 100, 1, 1, &formatPos),
                  column("HP A", K::Integer, 0, 100, 1, 1, &formatHp),
                  column("HP B", K::Integer, 0, 100, 1, 1, &formatHp),
                  column("AUTO LENGTH", K::Enum, 0, 3, 1, 1, &formatAutoLen),
                  column("AUTO", K::Bool, 0, 1, 1, 1, &formatAuto),
                  column("TOUCH STRIP", K::Enum, 0, 1, 1, 1, &formatStrip),
                  column("XFADER", K::Bool, 0, 1, 1, 1, &formatOnOff),
                  column("RES A", K::Integer, 0, 100, 1, 1, &formatRes),
                  column("RES B", K::Integer, 0, 100, 1, 1, &formatRes)};
        for (int i = 0; i < kKeyCount; ++i)
        {
            values_[static_cast<std::size_t>(i)] = kKeys[i].def;
            if (kKeys[i].saved && ctx_.settings != nullptr)
            {
                const auto t = ctx_.settings->text(kKeys[i].key);
                float v = 0;
                if (! t.empty() && std::from_chars(t.data(), t.data() + t.size(), v).ec == std::errc{})
                    values_[static_cast<std::size_t>(i)] = specs_[static_cast<std::size_t>(i)].clamp(v);
            }
        }
    }
    const ColumnSpec* spec(std::string_view key) const override
    {
        const int i = index(key);
        return i < 0 ? nullptr : &specs_[static_cast<std::size_t>(i)];
    }
    float get(std::string_view key, std::uint16_t) const override
    {
        const int i = index(key);
        return i < 0 ? 0.0f : values_[static_cast<std::size_t>(i)];
    }
    void set(std::string_view key, std::uint16_t, float value) override
    {
        if (key == "xf.engage")
        {
            engage();
            return;
        }
        const int i = index(key);
        if (i < 0)
            return;
        if (i == kPos || (i == kAuto && value >= 0.5f))
            engaged_ = true;
        const float v = specs_[static_cast<std::size_t>(i)].clamp(value);
        values_[static_cast<std::size_t>(i)] = v;
        if (kKeys[i].saved && ctx_.settings != nullptr)
        {
            char buf[24];
            std::snprintf(buf, sizeof buf, "%g", static_cast<double>(v));
            ctx_.settings->setText(kKeys[i].key, buf);
        }
        if (i == kPos || i == kAuto)
            setAt_ = now_;
        if (i == kPos || (i == kEnabled && v < 0.5f))
            values_[kAuto] = 0.0f; // a hand on the fader (or OFF) stops AUTO (the engine does the same)
        if (key == "xf.strip" && v >= 0.5f) // one at a time has the strip
        {
            if (router_.values().get("xy.strip", 0) >= 0.5f)
                router_.values().set("xy.strip", 0, 0.0f);
            if (ctx_.decks != nullptr)
                ctx_.decks->setStrip(-1, DeckHost::Strip::Off);
        }
        post(i);
    }
    bool lockOf(std::string_view, std::uint16_t, int, float&) const override { return false; }
    void setLock(std::string_view, std::uint16_t, int, float) override {}

    // Every UI frame: the whole set to a (re)started engine; the engine's moves back from the feed.
    void follow(const engine::UiFeed& f, double nowMs)
    {
        now_ = nowMs;
        if (! posted_ || f.blocks < lastBlocks_)
        {
            posted_ = true;
            values_[kPos] = 0.0f; // a new engine starts at A
            values_[kAuto] = 0.0f;
            for (int i = 0; i < kKeyCount; ++i)
                if (i != kAuto && i != kPos) // the fader only once engaged (else it would engage the engine)
                    post(i);
            if (engaged_)
                engage(true);
        }
        lastBlocks_ = f.blocks;
        engaged_ = engaged_ || f.xfadeEngaged; // the touch strip engages it in the engine
        if (nowMs - setAt_ > kEchoMs)
        {
            values_[kPos] = std::round(std::clamp(f.xfadePos, 0.0f, 1.0f) * 100.0f);
            values_[kAuto] = f.xfadeAuto ? 1.0f : 0.0f;
        }
    }

private:
    static int index(std::string_view key) noexcept
    {
        for (int i = 0; i < kKeyCount; ++i)
            if (kKeys[i].key == key)
                return i;
        return -1;
    }
    void engage(bool again = false)
    {
        if (engaged_ && ! again)
            return;
        engaged_ = true;
        if (ctx_.engine != nullptr)
            ctx_.engine->bridge().control(engine::bridge::ControlId::Xfade, 1.0f, false,
                                          static_cast<int>(XfField::Engage));
        post(kPos);
    }
    void post(int i)
    {
        if (ctx_.engine == nullptr)
            return;
        float v = values_[static_cast<std::size_t>(i)];
        if (i == kPos)
            v /= 100.0f;
        ctx_.engine->bridge().control(engine::bridge::ControlId::Xfade, v, false, static_cast<int>(kKeys[i].field));
    }

    AppContext& ctx_;
    UiRouter& router_;
    std::array<ColumnSpec, kKeyCount> specs_{};
    std::array<float, kKeyCount> values_{};
    bool posted_ = false, engaged_ = false;
    std::uint64_t lastBlocks_ = 0;
    double now_ = 0, setAt_ = -1e9;
};

struct XfPart
{
    XfPart(AppContext& c, UiRouter& r) : ctx(c), values(c, r)
    {
        view.toggle = [this](int track)
        {
            if (ctx.bus == nullptr || track < 0 || track >= base::kTracks)
                return;
            const bool b = ((view.groupB >> track) & 1u) != 0;
            if (auto cmd = domain::scenes::setXfadeGroup(ctx.bus->project(), scene, view.pattern, track, ! b))
                ctx.bus->execute(std::move(cmd));
            view.groupB = static_cast<std::uint16_t>(view.groupB ^ (1u << track)); // drawn at once
        };
    }
    void frame(double nowMs)
    {
        if (ctx.engine == nullptr)
            return;
        const auto f = ctx.engine->feed();
        values.follow(f, nowMs);
        scene = f.scene;
        view.pattern = f.pattern;
        view.groupB = 0;
        if (ctx.bus != nullptr)
        {
            const auto& pat =
                ctx.bus->project().scenes[f.scene & (base::kScenes - 1)].patterns[f.pattern & (base::kPatterns - 1)];
            for (int t = 0; t < base::kTracks; ++t)
                if (pat.xfadeB[static_cast<std::size_t>(t)])
                    view.groupB = static_cast<std::uint16_t>(view.groupB | 1u << t);
        }
        view.pos = values.get("xf.pos", 0) / 100.0f;
        view.enabled = values.get("xf.enabled", 0) >= 0.5f;
        view.autoRunning = view.enabled && values.get("xf.auto", 0) >= 0.5f;
        if (view.autoRunning && ! wasAuto_)
            target_ = view.pos < 0.5f ? 1.0f : 0.0f; // where this AUTO goes (the far side, as the engine)
        wasAuto_ = view.autoRunning;
        view.autoProgress = f.xfadeAuto ? f.xfadeProgress : 0.0f;
        view.autoTarget = view.autoRunning ? target_ : (view.pos < 0.5f ? 1.0f : 0.0f);
        view.autoPatterns = engine::mix::kXfadeAutoLengths[std::clamp(
            static_cast<int>(std::lround(values.get("xf.autoLen", 0))), 0, 3)];
        view.gain = f.xfadeGain;
    }
    AppContext& ctx;
    XfValues values;
    gui::screens::XfaderView view;
    int scene = 0;
    bool wasAuto_ = false;
    float target_ = 1.0f;
};
} // namespace

void registerXfaderViews(UiRouter& r, AppContext& context)
{
    auto part = std::make_shared<XfPart>(context, r);
    r.addValues("xf.", &part->values);
    r.addView(gui::screens::kXfaderView, [part] { return static_cast<const void*>(&part->view); });
    r.addFrame([part](double nowMs) { part->frame(nowMs); });
}
} // namespace app::frame
