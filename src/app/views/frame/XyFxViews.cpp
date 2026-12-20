// XY FX (freesp16; engine/fx/XyFx.h, gui/screens/xyfx): the xy.* values and the view "xyfx".
//
//   xy.effect, xy.mix, xy.hold, xy.xParam, xy.yParam, xy.strip,  preferences (the settings file, text values "xy.*")
//   xy.release, xy.output, xy.limiter, xy.tracks, xy.bypass
//   xy.x, xy.y, xy.touch, xy.reverse, xy.marble, xy.gravity      pad, finger, LOOPER's REVERSE, MARBLE and GRAVITY
//                                                                (this session)
//   xy.<effect>[+<second>].<option>                              the effects' options (FILTER TYPE / SLOPE, DELAY
//                                                                SYNC), preferences, through the view
//
// Every change reaches the engine as ControlId::Xy; the whole set again whenever the engine (re)starts (its block
// counter went back), so a new device starts where the user left off. The view lists the effects with their
// Master-slot knob captions and value texts (fx/Knobs.h).
#include "app/EngineHost.h"
#include "base/Limits.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/views/frame/FrameParts.h"

#include "engine/Engine.h"
#include "engine/fx/FxModel.h"
#include "engine/fx/XyFx.h"
#include "fx/EffectRegistry.h"
#include "fx/Knobs.h"
#include "gui/core/ColumnSpec.h"
#include "gui/core/Feeds.h"
#include "gui/screens/xyfx/XyFxView.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>

namespace app::frame
{
namespace
{
using engine::fxbank::kXyFxCount;
using engine::fxbank::kXyFxEffects;
using engine::fxbank::XyField;
using gui::ColumnSpec;

struct Key
{
    std::string_view key;
    XyField field;
    bool saved;
    float def;
};
constexpr Key kKeys[] = {
    {"xy.effect", XyField::Effect, true, 0.0f}, {"xy.x", XyField::X, false, 0.5f},
    {"xy.y", XyField::Y, false, 0.5f},          {"xy.touch", XyField::Touch, false, 0.0f},
    {"xy.hold", XyField::Hold, true, 0.0f},     {"xy.mix", XyField::Mix, true, 100.0f},
    {"xy.xParam", XyField::XParam, true, -1.0f}, {"xy.yParam", XyField::YParam, true, -1.0f},
    {"xy.strip", XyField::Strip, true, 0.0f},    {"xy.release", XyField::Release, true, 10.0f},
    {"xy.reverse", XyField::Reverse, false, 0.0f}, // LOOPER's REVERSE (this session)
    {"xy.output", XyField::Output, true, 0.0f},
    {"xy.limiter", XyField::Limiter, true, 1.0f}, // the safety limiter on the wet signal (on by default)
    {"xy.tracks", XyField::Tracks, true, base::xy::kOutput},
    {"xy.bypass", XyField::Tracks, true, 0.0f}, // only the effective selection goes to the audio thread
    {"xy.marble", XyField::Marble, false, 0.0f},
    {"xy.gravity", XyField::Gravity, false, 0.0f},
};
constexpr int kKeyCount = static_cast<int>(std::size(kKeys));

int formatPercent(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%ld %%", std::lround(v * 100.0f));
}
int formatOutput(const void*, float v, char* buf, int n) noexcept
{
    const auto label = gui::kXyOutputLabels[static_cast<std::size_t>(std::lround(v))];
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%.*s", static_cast<int>(label.size()),
                         label.data());
}
int formatMix(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%ld %%", std::lround(v));
}
int formatOnOff(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%s", v >= 0.5f ? "ON" : "OFF");
}
int formatGravity(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%s", gui::screens::gravityLabel(v));
}
int formatStrip(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%s", v >= 0.5f ? "XY" : "OFF");
}
int formatEffect(const void*, float v, char* buf, int n) noexcept
{
    const int i = std::clamp(static_cast<int>(std::lround(v)), 0, kXyFxCount - 1);
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%.*s",
                         static_cast<int>(kXyFxEffects[i].label.size()), kXyFxEffects[i].label.data());
}
int formatRelease(const void*, float v, char* buf, int n) noexcept
{
    const auto size = static_cast<std::size_t>(n > 0 ? n : 0);
    return v < 1000.0f ? std::snprintf(buf, size, "%ld ms", std::lround(v))
                       : std::snprintf(buf, size, "%.2f s", static_cast<double>(v) / 1000.0);
}
int formatKnob(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%s",
                         v < -1.5f ? "OFF" : (v < 0 ? "AUTO" : "--"));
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

class XyValues final : public gui::ParamSource
{
public:
    XyValues(AppContext& ctx, UiRouter& router) : ctx_(ctx), router_(router)
    {
        using K = ColumnSpec::Kind;
        specs_ = {column("EFFECT", K::Enum, 0, static_cast<float>(kXyFxCount - 1), 1, 1, &formatEffect),
                  column("X", K::Continuous, 0, 1, 0.01f, 0.001f, &formatPercent),
                  column("Y", K::Continuous, 0, 1, 0.01f, 0.001f, &formatPercent),
                  column("TOUCH", K::Bool, 0, 1, 1, 1, &formatOnOff),
                  column("HOLD", K::Bool, 0, 1, 1, 1, &formatOnOff),
                  column("DRY / WET", K::Integer, 0, 100, 1, 1, &formatMix),
                  column("X PARAM", K::Integer, engine::fxbank::kXyAxisOff, engine::fxbank::kXyKnobs - 1, 1, 1,
                         &formatKnob),
                  column("Y PARAM", K::Integer, engine::fxbank::kXyAxisOff, engine::fxbank::kXyKnobs - 1, 1, 1,
                         &formatKnob),
                  column("TOUCH STRIP", K::Enum, 0, 1, 1, 1, &formatStrip),
                  column("RELEASE", K::Integer, 10, engine::fxbank::kXyReleaseMaxMs, 50, 10, &formatRelease),
                  column("REVERSE", K::Bool, 0, 1, 1, 1, &formatOnOff),
                  column("OUTPUT", K::Enum, 0, engine::mix::kOutAssigns - 1, 1, 1, &formatOutput),
                  column("LIMITER", K::Bool, 0, 1, 1, 1, &formatOnOff),
                  column("TRACKS", K::Integer, base::xy::kGroupB, base::xy::kAllTracks, 1, 1, nullptr),
                  column("BYPASS", K::Bool, 0, 1, 1, 1, &formatOnOff),
                  column("MARBLE", K::Bool, 0, 1, 1, 1, &formatOnOff),
                  column("GRAVITY", K::Enum, 0, 2, 1, 1, &formatGravity)};
        static_assert(gui::kXyOutputLabels.size() == engine::mix::kOutAssigns);
        for (int i = 0; i < kKeyCount; ++i)
        {
            values_[static_cast<std::size_t>(i)] = kKeys[i].def;
            if (kKeys[i].saved && ctx_.settings != nullptr)
            {
                const auto t = ctx_.settings->text(kKeys[i].key);
                float v = 0;
                if (! t.empty() && std::from_chars(t.data(), t.data() + t.size(), v).ec == std::errc {})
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
        if (previewRelease_ && key == "xy.release")
            return 1500.0f;
        const int i = index(key);
        return i < 0 ? 0.0f : values_[static_cast<std::size_t>(i)];
    }
    void set(std::string_view key, std::uint16_t, float value) override
    {
        const int i = index(key);
        if (i < 0)
            return;
        if (key == "xy.gravity" && get("xy.marble", 0) < 0.5f)
            return;
        const float v = specs_[static_cast<std::size_t>(i)].clamp(value);
        values_[static_cast<std::size_t>(i)] = v;
        if (key == "xy.release")
            previewRelease_ = false;
        if (key == "xy.marble")
        {
            if (v < 0.5f)
            {
                // The queue can coalesce an off/on pair into just MARBLE on.
                const int gravity = index("xy.gravity");
                values_[static_cast<std::size_t>(gravity)] = 0.0f;
                post(gravity);
            }
            // Make the first throw audible at the 10 ms minimum. Only an
            // explicit RELEASE edit changes the saved setting.
            const int release = index("xy.release");
            previewRelease_ = v >= 0.5f && values_[static_cast<std::size_t>(release)] <= 10.0f;
            post(release);
        }
        if (kKeys[i].saved && ctx_.settings != nullptr)
        {
            char buf[24];
            std::snprintf(buf, sizeof buf, "%g", static_cast<double>(v));
            ctx_.settings->setText(kKeys[i].key, buf);
        }
        if (key == "xy.strip" && v >= 0.5f && router_.values().get("xf.strip", 0) >= 0.5f)
            router_.values().set("xf.strip", 0, 0.0f);
        post(i);
    }
    bool lockOf(std::string_view, std::uint16_t, int, float&) const override { return false; }
    void setLock(std::string_view, std::uint16_t, int, float) override {}

    // The whole set to the engine when it (re)started.
    void follow()
    {
        if (ctx_.engine == nullptr)
            return;
        const auto feed = ctx_.engine->engine().uiFeed();
        const auto blocks = feed.blocks;
        if (posted_ && blocks >= lastBlocks_)
        {
            // Coalesce changes while the bridge is full. A lost bypass or finger-up must not
            // leave the effect running until another gesture or a device restart.
            // The feed predates any retry. A moving marble must not replace an unsent knob position.
            const bool positionPending = pending_.test(index("xy.x")) || pending_.test(index("xy.y"));
            if (pending_.any())
                for (int i = 0; i < kKeyCount; ++i)
                    if (pending_.test(static_cast<std::size_t>(i)))
                        post(i);
            if (feed.xyMarbleSteps != lastMarbleSteps_)
            {
                lastMarbleSteps_ = feed.xyMarbleSteps;
                if (! positionPending && get("xy.touch", 0) == 0.0f && get("xy.marble", 0) != 0.0f)
                {
                    // Reflect the audio position without echoing a knob nudge back to the engine.
                    values_[static_cast<std::size_t>(index("xy.x"))] = feed.xyX;
                    values_[static_cast<std::size_t>(index("xy.y"))] = feed.xyY;
                }
            }
            lastBlocks_ = blocks;
            return;
        }
        lastBlocks_ = blocks;
        lastMarbleSteps_ = feed.xyMarbleSteps;
        posted_ = true;
        values_[3] = 0.0f; // no finger survives a restart
        for (int i = 0; i < kKeyCount; ++i)
            if (kKeys[i].key != "xy.bypass") // already included with xy.tracks
                post(i);
        if (resend)
            resend();
    }
    std::function<void()> resend; // the effects' options, after a restart

private:
    static constexpr int index(std::string_view key) noexcept
    {
        for (int i = 0; i < kKeyCount; ++i)
            if (kKeys[i].key == key)
                return i;
        return -1;
    }
    void post(int i)
    {
        if (ctx_.engine == nullptr)
            return;
        const auto field = kKeys[i].field;
        float value = values_[static_cast<std::size_t>(i)];
        if (field == XyField::Release)
            value = get("xy.release", 0);
        if (field == XyField::Tracks)
        {
            i = index("xy.tracks"); // bypass and assignment share one pending route
            value = get("xy.bypass", 0) >= 0.5f ? 0.0f : get("xy.tracks", 0);
        }
        const bool sent =
            ctx_.engine->bridge().control(engine::bridge::ControlId::Xy, value, false, static_cast<int>(field));
        pending_.set(static_cast<std::size_t>(i), ! sent);
    }

    AppContext& ctx_;
    UiRouter& router_;
    std::array<ColumnSpec, kKeyCount> specs_ {};
    std::array<float, kKeyCount> values_ {};
    std::bitset<kKeyCount> pending_;
    bool posted_ = false;
    bool previewRelease_ = false;
    std::uint32_t lastMarbleSteps_ = 0;
    std::uint64_t lastBlocks_ = 0;
};

// The options XY FX offers per effect (the option's key, how many of its labels: FILTER's TYPE without OFF). An option
// without labels (DELAY SYNC) is an OFF / ON switch.
struct OptionPick
{
    std::string_view effect, key;
    int count; // 0 = every label
};
constexpr OptionPick kOptionPicks[] = {{"filter", "type1", 3}, {"filter", "type2", 0}, {"delayBus", "sync", 0}};
constexpr std::string_view kOffOn[] = {"OFF", "ON"};
// An own effect's knob k at v as its screen writes it (engine/fx/XyOwn.h).
int formatOwn(engine::fxbank::XyOwn own, int k, float v, char* buf, std::size_t size) noexcept
{
    namespace fb = engine::fxbank;
    using O = fb::XyOwn;
    const auto label = [&](std::string_view l) {
        return std::snprintf(buf, size, "%.*s", static_cast<int>(l.size()), l.data());
    };
    const auto percent = [&] { return std::snprintf(buf, size, "%ld %%", std::lround(v * 100.0f)); };
    switch (own)
    {
    case O::NoiseSweep:
        if (k == 0)
        {
            const float hz = fb::noiseSweepHz(v);
            return hz < 1000.0f ? std::snprintf(buf, size, "%ld Hz", std::lround(hz))
                                : std::snprintf(buf, size, "%.1f kHz", static_cast<double>(hz) / 1000.0);
        }
        return percent();
    case O::Synth:
        if (k == 0) // PITCH: the nearest note, as C#3
        {
            static constexpr const char* kNames[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
            const int note = static_cast<int>(std::lround(fb::synthNote(v)));
            return std::snprintf(buf, size, "%s%d", kNames[note % 12], note / 12 - 1);
        }
        return percent();
    case O::Repeat:
    case O::Gate:
        if (k == 0)
            return label(fb::kRepeatLabels[fb::stepOf<std::size(fb::kRepeatLabels)>(v)]);
        return percent();
    case O::TapeStop:
        if (k == 0)
            return std::snprintf(buf, size, "%.2f s", static_cast<double>(fb::tapeStopSeconds(v)));
        return percent();
    case O::EchoOut:
    case O::Spiral:
    case O::PingPong:
        if (k == 0)
            return label(fb::kEchoLabels[fb::stepOf<std::size(fb::kEchoLabels)>(v)]);
        return percent();
    default: return percent();
    }
}
constexpr int kMaxOptions = 3;
// DELAY SYNC ON: TIME in beats, the delay's own table (fx/effects/SendDelay.cpp kSyncBeats, index rint(7v)).
constexpr std::string_view kSyncLabels[] = {"1/8", "1/4", "1/2", "3/4", "1", "2", "4", "8"};
// A pair's second effect's knob captions get its short name in front (both effects have a MIX).
std::string_view secondPrefix(std::string_view id) noexcept
{
    return id == "reverb" ? "REV " : (id == "delayBus" ? "DLY " : "");
}

struct XyPart
{
    struct Opt
    {
        std::string key;   // the preference "xy.<effect>[+<second>].<option>"
        int which = -1;    // XyField::Option's which: the descriptor's option index (+ 8: a pair's second effect)
        int value = 0;
        bool second = false;
        bool pending = false;
    };

    XyPart(AppContext& c, UiRouter& router) : ctx(c), values(c, router)
    {
        for (int i = 0; i < kXyFxCount; ++i)
        {
            const auto& x = kXyFxEffects[i];
            auto& e = effects[static_cast<std::size_t>(i)];
            e.label = x.label;
            e.kx = x.kx;
            e.ky = x.ky;
            if (x.looper) // XY FX's own LOOPER: LENGTH, DIRECTION, SPEED (engine/fx/XyFx.h)
            {
                e.name = "Looper";
                e.knobs[engine::fxbank::kLooperLength] = "LENGTH";
                e.knobs[engine::fxbank::kLooperDirection] = "DIRECTION";
                e.knobs[engine::fxbank::kLooperSpeed] = "SPEED";
                e.hasReverse = true; // the REVERSE button (xy.reverse) in the options' place
                continue;
            }
            if (const auto* spec = engine::fxbank::ownSpec(x.own)) // XY FX's own effects (engine/fx/XyOwn.h)
            {
                e.name = spec->name;
                for (std::size_t k = 0; k < spec->knobs.size(); ++k)
                    e.knobs[k] = spec->knobs[k];
                for (int o = 0; o < spec->optionCount && o < kMaxOptions; ++o)
                {
                    const auto& so = spec->options[static_cast<std::size_t>(o)];
                    e.options[static_cast<std::size_t>(o)] = {so.label, so.values};
                    auto& opt = opts[static_cast<std::size_t>(i)][static_cast<std::size_t>(o)];
                    std::string key(so.label);
                    for (auto& ch : key)
                        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                    opt.key = "xy." + std::string(x.id) + "." + key;
                    opt.which = o;
                    opt.value = so.def;
                    if (ctx.settings != nullptr)
                    {
                        const auto t = ctx.settings->text(opt.key);
                        int v = 0;
                        if (! t.empty() && std::from_chars(t.data(), t.data() + t.size(), v).ec == std::errc {})
                            opt.value = std::clamp(v, 0, static_cast<int>(so.values.size()) - 1);
                    }
                }
                e.optionCount = std::min(spec->optionCount, kMaxOptions);
                continue;
            }
            const auto* d = ::fx::EffectRegistry::builtin().find(x.id);
            const auto* d2 = x.second.empty() ? nullptr : ::fx::EffectRegistry::builtin().find(x.second);
            auto& name = names[static_cast<std::size_t>(i)];
            name = d != nullptr ? std::string(d->name) : std::string(x.label);
            if (! x.second.empty()) // a pair: "FILTER + REVERB" (the two full names would not fit the title)
            {
                name = std::string(x.label);
                if (const auto at = name.find(" / "); at != std::string::npos)
                    name.replace(at, 3, " + ");
            }
            e.name = name;
            const std::string prefKey =
                "xy." + std::string(x.id) + (x.second.empty() ? "" : "+" + std::string(x.second));
            for (int part = 0; part < (x.second.empty() ? 1 : 2); ++part)
            {
                const auto id = part == 0 ? x.id : x.second;
                const auto* desc = part == 0 ? d : d2;
                const auto* set = ::fx::effectParams(id, ::fx::kSlotMaster);
                if (set == nullptr)
                    continue;
                for (const auto& p : set->params)
                    if (p.k >= 0 && p.k < base::kKnobs)
                    {
                        auto& cap = captions[static_cast<std::size_t>(i)][static_cast<std::size_t>(part * 6 + p.k)];
                        cap = std::string(part == 0 ? "" : secondPrefix(id)) + std::string(p.label);
                        e.knobs[static_cast<std::size_t>(part * 6 + p.k)] = cap;
                    }
                for (const auto& pick : kOptionPicks)
                {
                    if (pick.effect != id)
                        continue;
                    for (const auto& o : set->options)
                    {
                        if (o.key != pick.key || e.optionCount >= kMaxOptions)
                            continue;
                        const auto labels = o.enumLabels.empty() ? std::span<const std::string_view>(kOffOn)
                                                                 : o.enumLabels;
                        const auto n = pick.count > 0 ? std::min<std::size_t>(static_cast<std::size_t>(pick.count),
                                                                              labels.size())
                                                      : labels.size();
                        const int at = e.optionCount++;
                        e.options[static_cast<std::size_t>(at)] = {o.label, labels.first(n)};
                        auto& opt = opts[static_cast<std::size_t>(i)][static_cast<std::size_t>(at)];
                        opt.key = prefKey + "." + std::string(o.key);
                        opt.second = part == 1;
                        const int which = desc != nullptr ? engine::fxbank::optionIndexOf(*desc, id, o.key) : -1;
                        opt.which = which < 0 ? -1 : which + (part == 1 ? engine::fxbank::XyFx::kOptions / 2 : 0);
                        opt.value = static_cast<int>(std::lround(o.defMaster));
                        if (ctx.settings != nullptr)
                        {
                            const auto t = ctx.settings->text(opt.key);
                            int v = 0;
                            if (! t.empty() && std::from_chars(t.data(), t.data() + t.size(), v).ec == std::errc {})
                                opt.value = std::clamp(v, 0, static_cast<int>(n) - 1);
                        }
                    }
                }
            }
        }
        view.effects = effects;
        view.fling = [this](float vx, float vy) {
            if (ctx.engine == nullptr)
                return;
            auto& bridge = ctx.engine->bridge();
            bridge.control(engine::bridge::ControlId::Xy, vx, false, static_cast<int>(XyField::Throw), 0);
            bridge.control(engine::bridge::ControlId::Xy, vy, false, static_cast<int>(XyField::Throw), 1);
        };
        view.format = [this](int effect, int k, float v, char* buf, int n) -> int {
            const auto& x = kXyFxEffects[std::clamp(effect, 0, kXyFxCount - 1)];
            const auto size = static_cast<std::size_t>(n > 0 ? n : 0);
            if (x.looper && k == engine::fxbank::kLooperDirection)
                return std::snprintf(buf, size, "%s", engine::fxbank::looperReverse(v) ? "REVERSE" : "FORWARD");
            if (x.looper && k == engine::fxbank::kLooperLength)
            {
                const auto l = engine::fxbank::kLooperLabels[engine::fxbank::looperStep(v)];
                return std::snprintf(buf, size, "%.*s", static_cast<int>(l.size()), l.data());
            }
            if (x.looper)
                return std::snprintf(buf, size, "%.2fx", static_cast<double>(engine::fxbank::looperSpeed(v)));
            if (x.own != engine::fxbank::XyOwn::None)
                return formatOwn(x.own, k, v, buf, size);
            const bool second = k >= base::kKnobs;
            const auto id = second ? x.second : x.id;
            if (id.empty())
                return std::snprintf(buf, size, "--");
            const int kk = second ? k - base::kKnobs : k;
            if (id == "delayBus" && kk == 0 && syncOn(effect)) // DELAY SYNC: TIME in beats
            {
                const auto l = kSyncLabels[std::clamp(static_cast<int>(std::lround(v * 7.0f)), 0, 7)];
                return std::snprintf(buf, size, "%.*s BEAT", static_cast<int>(l.size()), l.data());
            }
            const auto* set = ::fx::effectParams(id, ::fx::kSlotMaster);
            const auto* def = set != nullptr ? ::fx::paramByK(*set, kk) : nullptr;
            if (def == nullptr)
                return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%ld %%", std::lround(v * 100.0f));
            const auto f = def->format != nullptr ? def->format : ::fx::freeFormatter(def->family);
            if (f != nullptr)
                return f(v, buf, n);
            return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%.2f", static_cast<double>(v));
        };
        view.option = [this](int effect, int i) {
            const auto* o = opt(effect, i);
            return o != nullptr ? o->value : 0;
        };
        view.setOption = [this](int effect, int i, int value) {
            auto* o = opt(effect, i);
            const auto& info = effects[static_cast<std::size_t>(effect)].options[static_cast<std::size_t>(i)];
            if (o == nullptr || info.values.empty())
                return;
            o->value = std::clamp(value, 0, static_cast<int>(info.values.size()) - 1);
            if (ctx.settings != nullptr)
                ctx.settings->setText(o->key, std::to_string(o->value));
            post(effect, *o);
        };
        values.resend = [this] {
            for (int e = 0; e < kXyFxCount; ++e)
                for (auto& o : opts[static_cast<std::size_t>(e)])
                    if (o.which >= 0)
                        post(e, o);
        };
    }
    bool syncOn(int effect) const // the effect's DELAY SYNC option is ON
    {
        if (effect < 0 || effect >= kXyFxCount)
            return false;
        for (const auto& o : opts[static_cast<std::size_t>(effect)])
            if (o.key.ends_with(".sync"))
                return o.value != 0;
        return false;
    }
    Opt* opt(int effect, int i)
    {
        if (effect < 0 || effect >= kXyFxCount || i < 0 || i >= effects[static_cast<std::size_t>(effect)].optionCount)
            return nullptr;
        return &opts[static_cast<std::size_t>(effect)][static_cast<std::size_t>(i)];
    }
    void post(int effect, Opt& o)
    {
        if (ctx.engine == nullptr || o.which < 0)
            return;
        o.pending = ! ctx.engine->bridge().control(engine::bridge::ControlId::Xy, static_cast<float>(o.value), false,
                                                  static_cast<int>(XyField::Option),
                                                  effect * engine::fxbank::XyFx::kOptions + o.which);
        pendingOptions |= o.pending;
    }
    void follow()
    {
        values.follow();
        if (! pendingOptions)
            return;
        pendingOptions = false;
        for (int e = 0; e < kXyFxCount; ++e)
            for (auto& o : opts[static_cast<std::size_t>(e)])
                if (o.pending)
                    post(e, o);
    }
    bool pendingOptions = false;
    AppContext& ctx;
    XyValues values;
    std::array<gui::screens::XyFxEffectInfo, kXyFxCount> effects {};
    std::array<std::array<Opt, kMaxOptions>, kXyFxCount> opts {};
    std::array<std::string, kXyFxCount> names {};                                 // a pair's "Filter + Reverb"
    std::array<std::array<std::string, engine::fxbank::kXyKnobs>, kXyFxCount> captions {}; // the knobs' captions
    gui::screens::XyFxView view;
};
} // namespace

void registerXyFxViews(UiRouter& r, AppContext& context)
{
    auto part = std::make_shared<XyPart>(context, r);
    r.addValues("xy.", &part->values);
    r.addView(gui::screens::kXyFxView, [part] { return static_cast<const void*>(&part->view); });
    r.addFrame([part](double) { part->follow(); });
}
} // namespace app::frame
