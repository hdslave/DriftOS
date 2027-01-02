#include "app/XyPad.h"

#include "base/Limits.h"
#include "base/XyGravity.h"
#include "engine/Engine.h"
#include "engine/fx/FxModel.h"
#include "engine/fx/XyFilter.h"
#include "fx/EffectRegistry.h"
#include "fx/Knobs.h"
#include "gui/core/Feeds.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <span>
#include <utility>

namespace app
{
namespace
{
using engine::fxbank::kXyFxCount;
using engine::fxbank::kXyFxEffects;
using engine::fxbank::XyField;
using gui::ColumnSpec;

struct Key
{
    std::string_view name;
    XyField field;
    bool saved;
    float def;
    bool output = false; // of a pad with Home::output
};
constexpr Key kKeys[] = {
    {"effect", XyField::Effect, true, 0.0f}, {"x", XyField::X, false, 0.5f},
    {"y", XyField::Y, false, 0.5f},          {"touch", XyField::Touch, false, 0.0f},
    {"hold", XyField::Hold, true, 0.0f},     {"mix", XyField::Mix, true, 100.0f},
    {"xParam", XyField::XParam, true, -1.0f}, {"yParam", XyField::YParam, true, -1.0f},
    {"strip", XyField::Strip, true, 0.0f, true}, {"release", XyField::Release, true, 10.0f},
    {"reverse", XyField::Reverse, false, 0.0f}, // LOOPER's REVERSE (this session)
    {"output", XyField::Output, true, 0.0f, true},
    {"limiter", XyField::Limiter, true, 1.0f}, // the safety limiter on the wet signal (on by default)
    {"tracks", XyField::Tracks, true, base::xy::kOutput, true},
    {"bypass", XyField::Tracks, true, 0.0f, true}, // only the effective selection goes to the audio thread
    {"marble", XyField::Marble, false, 0.0f},
    {"gravity", XyField::Gravity, false, 0.0f},
};
static_assert(std::size(kKeys) == XyPad::kKeyCount);
constexpr int keyAt(std::string_view name) noexcept
{
    int i = 0;
    while (kKeys[i].name != name)
        ++i;
    return i;
}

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

const std::array<ColumnSpec, XyPad::kKeyCount>& columns()
{
    using K = ColumnSpec::Kind;
    static const std::array<ColumnSpec, XyPad::kKeyCount> specs {
        column("EFFECT", K::Enum, 0, static_cast<float>(kXyFxCount - 1), 1, 1, &formatEffect),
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
    return specs;
}

float parsed(const std::string& text, float otherwise) noexcept
{
    float v = 0;
    const auto r = std::from_chars(text.data(), text.data() + text.size(), v);
    return r.ec == std::errc {} ? v : otherwise;
}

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
// DELAY SYNC ON: TIME in beats, the delay's own table (fx/effects/SendDelay.cpp kSyncBeats, index rint(7v)).
constexpr std::string_view kSyncLabels[] = {"1/8", "1/4", "1/2", "3/4", "1", "2", "4", "8"};
// A pair's second effect's knob captions get its short name in front (both effects have a MIX).
std::string_view secondPrefix(std::string_view id) noexcept
{
    return id == "reverb" ? "REV " : (id == "delayBus" ? "DLY " : "");
}

// The effects as the screens list them, and where their options are kept. The same for every pad.
struct Catalogue
{
    struct Option
    {
        std::string name; // "<effect>[+<second>].<option>"
        int which = -1;   // XyField::Option's which: the descriptor's option index (+ 8: a pair's second effect)
        int def = 0, count = 0;
    };
    std::array<gui::screens::XyFxEffectInfo, kXyFxCount> effects {};
    std::array<std::array<Option, XyPad::kMaxOptions>, kXyFxCount> options {};
    std::array<std::string, kXyFxCount> names {}; // a pair's "Filter + Reverb"
    std::array<std::array<std::string, engine::fxbank::kXyKnobs>, kXyFxCount> captions {}; // the knobs' captions

    static const Catalogue& get()
    {
        static const Catalogue c;
        return c;
    }
    const Option* option(int effect, int i) const noexcept
    {
        if (effect < 0 || effect >= kXyFxCount || i < 0 || i >= effects[static_cast<std::size_t>(effect)].optionCount)
            return nullptr;
        return &options[static_cast<std::size_t>(effect)][static_cast<std::size_t>(i)];
    }

private:
    Catalogue()
    {
        for (int i = 0; i < kXyFxCount; ++i)
            fill(static_cast<std::size_t>(i));
    }
    void fill(std::size_t i)
    {
        const auto& x = kXyFxEffects[i];
        auto& e = effects[i];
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
            return;
        }
        if (const auto* spec = engine::fxbank::ownSpec(x.own)) // XY FX's own effects (engine/fx/XyOwn.h)
        {
            e.name = spec->name;
            for (std::size_t k = 0; k < spec->knobs.size(); ++k)
                e.knobs[k] = spec->knobs[k];
            for (int o = 0; o < spec->optionCount && o < XyPad::kMaxOptions; ++o)
            {
                const auto& so = spec->options[static_cast<std::size_t>(o)];
                e.options[static_cast<std::size_t>(o)] = {so.label, so.values};
                auto& opt = options[i][static_cast<std::size_t>(o)];
                std::string key(so.label);
                for (auto& ch : key)
                    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                opt = {std::string(x.id) + "." + key, o, so.def, static_cast<int>(so.values.size())};
            }
            e.optionCount = std::min(spec->optionCount, XyPad::kMaxOptions);
            return;
        }
        const auto* d = ::fx::EffectRegistry::builtin().find(x.id);
        const auto* d2 = x.second.empty() ? nullptr : ::fx::EffectRegistry::builtin().find(x.second);
        auto& name = names[i];
        name = d != nullptr ? std::string(d->name) : std::string(x.label);
        if (! x.second.empty()) // a pair: "FILTER + REVERB" (the two full names would not fit the title)
        {
            name = std::string(x.label);
            if (const auto slash = name.find(" / "); slash != std::string::npos)
                name.replace(slash, 3, " + ");
        }
        e.name = name;
        const std::string prefKey = std::string(x.id) + (x.second.empty() ? "" : "+" + std::string(x.second));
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
                    auto& cap = captions[i][static_cast<std::size_t>(part * 6 + p.k)];
                    cap = std::string(part == 0 ? "" : secondPrefix(id)) + std::string(p.label);
                    e.knobs[static_cast<std::size_t>(part * 6 + p.k)] = cap;
                }
            for (const auto& pick : kOptionPicks)
            {
                if (pick.effect != id)
                    continue;
                for (const auto& o : set->options)
                {
                    if (o.key != pick.key || e.optionCount >= XyPad::kMaxOptions)
                        continue;
                    const auto labels = o.enumLabels.empty() ? std::span<const std::string_view>(kOffOn)
                                                             : o.enumLabels;
                    const auto n = pick.count > 0 ? std::min<std::size_t>(static_cast<std::size_t>(pick.count),
                                                                          labels.size())
                                                  : labels.size();
                    const int at = e.optionCount++;
                    e.options[static_cast<std::size_t>(at)] = {o.label, labels.first(n)};
                    auto& opt = options[i][static_cast<std::size_t>(at)];
                    opt.name = prefKey + "." + std::string(o.key);
                    const int which = desc != nullptr ? engine::fxbank::optionIndexOf(*desc, id, o.key) : -1;
                    opt.which = which < 0 ? -1 : which + (part == 1 ? engine::fxbank::XyFx::kOptions / 2 : 0);
                    opt.def = static_cast<int>(std::lround(o.defMaster));
                    opt.count = static_cast<int>(n);
                }
            }
        }
    }
};
} // namespace

XyPad::XyPad(Home home) : home_(std::move(home))
{
    for (int i = 0; i < kKeyCount; ++i)
        values_[static_cast<std::size_t>(i)] = kKeys[i].def;
    reload();
    view_.effects = Catalogue::get().effects;
    view_.fling = [this](float vx, float vy) {
        home_.send(XyField::Throw, vx, 0);
        home_.send(XyField::Throw, vy, 1);
    };
    view_.format = [this](int effect, int k, float v, char* buf, int n) { return format(effect, k, v, buf, n); };
    view_.option = [this](int effect, int i) {
        return Catalogue::get().option(effect, i) != nullptr
                   ? options_[static_cast<std::size_t>(effect)][static_cast<std::size_t>(i)]
                   : 0;
    };
    view_.setOption = [this](int effect, int i, int value) {
        const auto* o = Catalogue::get().option(effect, i);
        if (o == nullptr || o->count == 0)
            return;
        auto& now = options_[static_cast<std::size_t>(effect)][static_cast<std::size_t>(i)];
        now = std::clamp(value, 0, o->count - 1);
        home_.setText(o->name, std::to_string(now));
        postOption(effect, i);
    };
}

void XyPad::reload()
{
    const auto& specs = columns();
    for (int i = 0; i < kKeyCount; ++i)
        if (kKeys[i].saved && (home_.output || ! kKeys[i].output))
        {
            auto& now = values_[static_cast<std::size_t>(i)];
            const auto saved = parsed(home_.text(kKeys[i].name), kKeys[i].def);
            // Older masks can include silent tracks. Drop only those bits.
            const auto mapped = i == keyAt("tracks") && saved > 0
                ? static_cast<float>(base::xy::selection(static_cast<int>(std::min(saved, 65535.0f)))) : saved;
            const float v = specs[static_cast<std::size_t>(i)].clamp(mapped);
            if (std::exchange(now, v) != v && posted_)
                post(i);
        }
    for (int e = 0; e < kXyFxCount; ++e)
        for (int i = 0; i < kMaxOptions; ++i)
            if (const auto* o = Catalogue::get().option(e, i); o != nullptr && o->count > 0)
            {
                auto& now = options_[static_cast<std::size_t>(e)][static_cast<std::size_t>(i)];
                const auto text = home_.text(o->name);
                int v = o->def;
                if (! text.empty())
                    (void) std::from_chars(text.data(), text.data() + text.size(), v);
                v = std::clamp(v, 0, o->count - 1);
                if (std::exchange(now, v) != v && posted_)
                    postOption(e, i);
            }
}

int XyPad::index(std::string_view key) const noexcept
{
    if (! key.starts_with(home_.prefix))
        return -1;
    key.remove_prefix(home_.prefix.size());
    for (int i = 0; i < kKeyCount; ++i)
        if (kKeys[i].name == key)
            return home_.output || ! kKeys[i].output ? i : -1;
    return -1;
}

const ColumnSpec* XyPad::spec(std::string_view key) const
{
    const int i = index(key);
    return i < 0 ? nullptr : &columns()[static_cast<std::size_t>(i)];
}

float XyPad::get(std::string_view key, std::uint16_t) const
{
    const int i = index(key);
    if (previewRelease_ && i == keyAt("release"))
        return 1500.0f;
    return i < 0 ? 0.0f : value(i);
}

void XyPad::set(std::string_view key, std::uint16_t, float v)
{
    const int i = index(key);
    if (i < 0 || (i == keyAt("gravity") && value(keyAt("marble")) < 0.5f))
        return;
    v = columns()[static_cast<std::size_t>(i)].clamp(v);
    values_[static_cast<std::size_t>(i)] = v;
    if (i == keyAt("release"))
        previewRelease_ = false;
    if (i == keyAt("marble"))
    {
        if (v < 0.5f)
        {
            // The queue can coalesce an off/on pair into just MARBLE on.
            values_[static_cast<std::size_t>(keyAt("gravity"))] = 0.0f;
            post(keyAt("gravity"));
        }
        // Make the first throw audible at the 10 ms minimum. Only an
        // explicit RELEASE edit changes the saved setting.
        previewRelease_ = v >= 0.5f && value(keyAt("release")) <= 10.0f;
        post(keyAt("release"));
    }
    if (kKeys[i].saved)
    {
        char buf[24];
        std::snprintf(buf, sizeof buf, "%g", static_cast<double>(v));
        home_.setText(kKeys[i].name, buf);
    }
    post(i);
}

// The whole set to the engine when it (re)started.
void XyPad::follow()
{
    const auto feed = home_.feed();
    if (! feed)
        return;
    if (posted_ && feed->blocks >= lastBlocks_)
    {
        // Coalesce changes while the queue is full. A lost bypass or finger-up must not
        // leave the effect running until another gesture or a device restart.
        // The feed predates any retry. A moving marble must not replace an unsent knob position.
        const bool positionPending = pending_.test(keyAt("x")) || pending_.test(keyAt("y"));
        if (pending_.any())
            for (int i = 0; i < kKeyCount; ++i)
                if (pending_.test(static_cast<std::size_t>(i)))
                    post(i);
        if (feed->marbleSteps != lastMarbleSteps_)
        {
            lastMarbleSteps_ = feed->marbleSteps;
            if (! positionPending && value(keyAt("touch")) == 0.0f && value(keyAt("marble")) != 0.0f)
            {
                // Reflect the audio position without echoing a knob nudge back to the engine.
                values_[static_cast<std::size_t>(keyAt("x"))] = feed->x;
                values_[static_cast<std::size_t>(keyAt("y"))] = feed->y;
            }
        }
        lastBlocks_ = feed->blocks;
        if (std::exchange(anyOptionPending_, false))
            for (int e = 0; e < kXyFxCount; ++e)
                for (int i = 0; i < kMaxOptions; ++i)
                    if (optionsPending_[static_cast<std::size_t>(e)][static_cast<std::size_t>(i)])
                        postOption(e, i);
        return;
    }
    lastBlocks_ = feed->blocks;
    lastMarbleSteps_ = feed->marbleSteps;
    posted_ = true;
    values_[static_cast<std::size_t>(keyAt("touch"))] = 0.0f; // no finger survives a restart
    for (int i = 0; i < kKeyCount; ++i)
        if (i != keyAt("bypass")) // already included with tracks
            post(i);
    for (int e = 0; e < kXyFxCount; ++e)
        for (int i = 0; i < kMaxOptions; ++i)
            postOption(e, i);
}

void XyPad::post(int i)
{
    if (! home_.output && kKeys[i].output)
        return;
    const auto field = kKeys[i].field;
    float v = value(i);
    if (field == XyField::Release && previewRelease_)
        v = 1500.0f;
    if (field == XyField::Tracks)
    {
        i = keyAt("tracks"); // bypass and assignment share one pending route
        v = value(keyAt("bypass")) >= 0.5f ? 0.0f : value(i);
    }
    pending_.set(static_cast<std::size_t>(i), ! home_.send(field, v, 0));
}

void XyPad::postOption(int effect, int i)
{
    const auto* o = Catalogue::get().option(effect, i);
    if (o == nullptr || o->which < 0)
        return;
    const auto e = static_cast<std::size_t>(effect), k = static_cast<std::size_t>(i);
    optionsPending_[e][k] = ! home_.send(XyField::Option, static_cast<float>(options_[e][k]),
                                         effect * engine::fxbank::XyFx::kOptions + o->which);
    anyOptionPending_ |= optionsPending_[e][k];
}

bool XyPad::syncOn(int effect) const // the effect's DELAY SYNC option is ON
{
    for (int i = 0; i < kMaxOptions; ++i)
        if (const auto* o = Catalogue::get().option(effect, i); o != nullptr && o->name.ends_with(".sync"))
            return options_[static_cast<std::size_t>(effect)][static_cast<std::size_t>(i)] != 0;
    return false;
}

int XyPad::format(int effect, int k, float v, char* buf, int n) const
{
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
    if (id == "filter" && kk == 3)
    {
        // Like the slot display, show time per decade of cutoff.
        const double seconds = engine::fxbank::XyFilter::glideSeconds(static_cast<double>(v));
        return std::snprintf(buf, size, "%ld ms", std::lround(1000.0 * seconds / 3.0));
    }
    if (id == "filter" && kk == 2)
    {
        // Velvet's Q depends on the selected type and cutoff. X wins when
        // both axes select cutoff, as in XyFx::pushXY.
        const int kx = static_cast<int>(value(keyAt("xParam")));
        const int ky = static_cast<int>(value(keyAt("yParam")));
        const bool onX = (kx == -1 ? x.kx : kx) == 0;
        const bool onY = (ky == -1 ? x.ky : ky) == 0;
        const float cut = onX ? value(keyAt("x")) : onY ? value(keyAt("y")) : engine::fxbank::XyFilter::defaultCutoff;
        const int mode = view_.option(effect, 0);
        const double q = engine::fxbank::XyFilter::resonance(static_cast<double>(cut), static_cast<double>(v), mode);
        return std::snprintf(buf, size, "%.1f", q);
    }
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
}
} // namespace app
