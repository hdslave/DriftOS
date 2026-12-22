#include "domain/FxPresets.h"

#include "domain/FxEdits.h"
#include "edit/CommandBus.h"
#include "engine/fx/FxModel.h"
#include "fx/Knobs.h"
#include "model/Project.h"

#include <algorithm>
#include <charconv>
#include <optional>

namespace domain
{
namespace
{
constexpr std::string_view kHead = "fx-v1";

// The bundled presets: steps of each knob's grid (the value the knob shows for most knobs: ms, %, Hz × 10 …; the
// frequency knobs step 100 per octave from 20 Hz) and option values. Keys a slot kind does not have are skipped.
constexpr FxFactoryPreset kChorus[] = {
    {"Classic Wide", "rate=8;width=60;phase=90;delay=40;mix=40"},
    {"Slow Shimmer", "rate=3;width=80;phase=180;delay=70;mix=35"},
    {"Thick Ensemble", "rate=15;width=100;phase=120;delay=90;mix=50"},
    {"Vibrato", "rate=55;width=35;phase=0;delay=20;mix=100"},
};
constexpr FxFactoryPreset kFlanger[] = {
    {"Jet Sweep", "rate=10;width=90;phase=0;delay=20;feedback=75;mix=50"},
    {"Metallic Ring", "rate=25;width=50;phase=90;delay=8;feedback=90;mix=50"},
    {"Gentle Swirl", "rate=5;width=60;phase=180;delay=35;feedback=30;mix=35"},
};
constexpr FxFactoryPreset kPhaser[] = {
    {"Slow Phase", "rate=20;width=80;phase=90;frequency=128;feedback=40;mix=50"},
    {"Funk Wobble", "rate=250;width=70;phase=0;frequency=102;feedback=60;mix=60"},
    {"Deep Space", "rate=8;width=100;phase=180;frequency=179;feedback=80;mix=50"},
};
constexpr FxFactoryPreset kEq2[] = {
    {"Low Cut Clean", "type1=0;b1freq=232;b1q=7;b1gain=0;type2=3;b2freq=864;b2gain=0;b2q=7"},
    {"Air & Weight", "type1=4;b1freq=200;b1gain=4;b1q=7;type2=3;b2freq=897;b2gain=5;b2q=7"},
    {"Mid Scoop", "type1=2;b1freq=564;b1gain=-6;b1q=15;type2=3;b2freq=864;b2gain=2;b2q=7"},
    {"Telephone", "type1=0;b1freq=432;b1q=10;b1gain=0;type2=1;b2freq=723;b2q=10;b2gain=0"},
};
constexpr FxFactoryPreset kDynamicEq[] = {
    {"Tame Kick", "b1freq=181;b1q=13;b1range=-60;b1thresh=-210;b1attack=45;b1release=51"},
    {"Clear Low Mids", "b2freq=389;b2q=15;b2range=-45;b2thresh=-270;b2ratio=22;b2release=57"},
    {"De-ess", "b4freq=842;b4q=25;b4range=-80;b4thresh=-300;b4ratio=50;b4attack=14;b4release=31"},
    {"Quiet Detail", "b3freq=712;b3mode=2;b3range=32;b3thresh=-300;b3attack=62;b3release=38;output=-32"},
    {"Drum Bus", "b1shape=0;b1q=7;b1range=-30;b1attack=67;b2range=-25;b2thresh=-300;"
                 "b3range=18;b3thresh=-250;b4shape=2;b4q=7;b4range=-30;b4thresh=-320;output=-18"},
};
constexpr FxFactoryPreset kFilter[] = {
    {"Dark Low Pass", "type1=0;type2=1;cutoff=591;q=12;mix=100"},
    {"Resonant Sweep", "type1=0;type2=1;cutoff=500;q=60;glide=40;mix=100"},
    {"Thin High Pass", "type1=1;type2=0;cutoff=432;q=8;mix=100"},
    {"Band Focus", "type1=2;type2=0;cutoff=564;q=30;mix=100"},
};
constexpr FxFactoryPreset kDelay[] = {
    {"Slapback", "type1=0;time=110;feedback=10;hiCut=60;mix=30"},
    {"Dub Echo", "type1=1;time=375;feedback=62;hiCut=35;loCut=25;mix=35"},
    {"Long Tape", "type1=1;time=750;feedback=55;hiCut=25;loCut=15;mix=30"},
    {"Ping Space", "type1=0;time=500;feedback=45;hiCut=70;spread=100;mix=30"},
    {"Short Doubler", "type1=0;time=30;feedback=0;hiCut=100;mix=45"},
};
constexpr FxFactoryPreset kReverb[] = {
    {"Small Room", "preDelay=5;room=20;time=8;damping=40;spread=30;mix=25"},
    {"Bright Plate", "preDelay=10;room=50;time=16;damping=20;spread=60;mix=30"},
    {"Large Hall", "preDelay=25;room=85;time=26;damping=35;spread=80;mix=35"},
    {"Infinite Wash", "preDelay=40;room=99;time=60;damping=50;spread=100;mix=50"},
};
constexpr FxFactoryPreset kLofi[] = {
    {"Cassette", "type1=1;type2=1;preamp=4;reduction=110;bits=13;cutoff=800;resonance=7;mix=100"},
    {"8-Bit Crunch", "type1=3;type2=1;preamp=8;reduction=76;bits=7;mix=100"},
    {"Old Radio", "type1=2;type2=1;preamp=12;reduction=127;bits=17;cutoff=600;resonance=20;mix=100"},
    {"Sampler 12", "type1=1;type2=1;preamp=0;reduction=101;bits=11;cutoff=870;resonance=5;mix=100"},
};
constexpr FxFactoryPreset kDistortion[] = {
    {"Warm Drive", "drive=16;tone=750;loFreq=0;hiFreq=1000;dynamics=30;mix=100"},
    {"Fuzz", "drive=70;tone=650;loFreq=250;hiFreq=850;dynamics=0;mix=100"},
    {"Parallel Grit", "drive=40;tone=900;loFreq=0;hiFreq=1000;dynamics=10;mix=40"},
    {"Broken Speaker", "drive=56;tone=600;loFreq=400;hiFreq=700;dynamics=0;mix=100"},
};
constexpr FxFactoryPreset kCompressor[] = {
    {"Glue", "type2=1;threshold=-18;ratio=20;attack=37;release=300;gain=3;mix=100"},
    {"Punchy Drums", "type2=0;threshold=-24;ratio=40;attack=25;release=120;gain=6;mix=100"},
    {"Squash", "type2=0;threshold=-36;ratio=120;attack=2;release=80;gain=12;mix=100"},
    {"New York", "type2=1;threshold=-30;ratio=60;attack=5;release=150;gain=10;mix=45"},
};
constexpr FxFactoryPreset kDucker[] = {
    {"Pump", "attack=50;attackCurve=0;release=2500;releaseCurve=40;depth=80"},
    {"Gentle Sidechain", "attack=200;attackCurve=0;release=4000;releaseCurve=20;depth=50"},
    {"Hard Gate", "attack=10;attackCurve=0;release=1200;releaseCurve=-40;depth=100"},
};
constexpr FxFactoryPreset kVpitch[] = {
    {"Octave Down", "pitch=-12;fine=0;delay=0;feedback=0;age=35;mix=50"},
    {"Fifth Up", "pitch=7;fine=0;delay=0;feedback=0;age=30;mix=40"},
    {"Detune Chorus", "pitch=0;fine=12;delay=20;feedback=0;age=20;mix=50"},
    {"Shimmer Climb", "pitch=12;fine=0;delay=80;feedback=45;age=50;mix=35"},
};

constexpr FxFactoryPreset kImager[] = {
    {"Wide Master", "width=130;space=0;monoBass=61;air=4;balance=0;mix=100"},
    {"Mono to Stereo", "width=100;space=60;monoBass=45;air=6;balance=0;mix=100"},
    {"Narrow Lows", "width=110;space=0;monoBass=75;air=0;balance=0;mix=100"},
    {"Mono Check", "width=0;space=0;monoBass=0;air=0;balance=0;mix=100"},
};
constexpr FxFactoryPreset kFreqShift[] = {
    {"Barber Pole Up", "shift=15;feedback=80;delay=55;spread=0;ring=0;mix=50"},
    {"Barber Pole Down", "shift=-15;feedback=80;delay=55;spread=0;ring=0;mix=50"},
    {"Metal Bells", "shift=55;feedback=30;delay=30;spread=0;ring=0;mix=60"},
    {"Stereo Drift", "shift=8;feedback=0;delay=37;spread=100;ring=0;mix=50"},
    {"Ring Mod", "shift=45;feedback=0;delay=37;spread=0;ring=100;mix=100"},
};
constexpr FxFactoryPreset kResonator[] = {
    {"Tuned Drums", "note=36;chord=1;decay=35;bright=60;spread=20;mix=50"},
    {"Minor Pad", "note=45;chord=4;decay=85;bright=50;spread=60;mix=40"},
    {"Steel Strings", "note=40;chord=2;decay=65;bright=90;spread=30;mix=45"},
    {"Dark Drone", "note=31;chord=1;decay=100;bright=20;spread=80;mix=35"},
};
constexpr FxFactoryPreset kPingpong[] = {
    {"Classic Bounce", "sync=0;type1=0;time=375;feedback=45;hiCut=75;loCut=25;width=100;mix=35"},
    {"Dub Throw", "sync=0;type1=0;time=500;feedback=70;hiCut=45;loCut=40;width=100;mix=40"},
    {"Wide Slap", "sync=0;type1=1;time=90;feedback=15;hiCut=85;loCut=20;width=100;mix=30"},
    {"Narrow Tail", "sync=0;type1=0;time=250;feedback=60;hiCut=60;loCut=35;width=45;mix=30"},
};

// TRANCE GATE: each of a..d is four levels in base 4, first step high.
constexpr FxFactoryPreset kTranceGate[] = {
    {"Classic Sixteenths", "division=10;length=16;width=54;attack=2;release=9;mix=100;"
     "a=255;b=255;c=255;d=255;swing=50;rotate=0;type1=0;type2=0"},
    {"Offbeat Lift", "division=7;length=8;width=79;attack=8;release=43;mix=100;"
     "a=51;b=51;c=51;d=51;swing=50;rotate=0;type1=0;type2=0"},
    {"Sidechain Swell", "division=4;length=4;width=12;attack=86;release=3;mix=100;"
     "a=255;b=255;c=255;d=255;swing=50;rotate=0;type1=0;type2=1"},
    {"Skipping Glass", "division=10;length=16;width=46;attack=2;release=19;mix=95;"
     "a=201;b=140;c=228;d=142;swing=61;rotate=0;type1=1;type2=0"},
    {"Triplet Rush", "division=9;length=12;width=62;attack=4;release=14;mix=100;"
     "a=235;b=46;c=114;d=235;swing=50;rotate=0;type1=0;type2=0"},
    {"Mirror Steps", "division=10;length=16;width=87;attack=6;release=12;mix=100;"
     "a=224;b=204;c=99;d=36;swing=50;rotate=0;type1=4;type2=0"},
    {"Seven Steps", "division=8;length=7;width=72;attack=4;release=21;mix=100;"
     "a=203;b=99;c=39;d=35;swing=53;rotate=0;type1=2;type2=0"},
    {"Stereo Switch", "division=7;length=8;width=100;attack=8;release=8;mix=100;"
     "a=204;b=216;c=204;d=216;swing=50;rotate=0;type1=5;type2=0"},
    {"Dotted Drift", "division=5;length=8;width=84;attack=59;release=119;mix=72;"
     "a=201;b=228;c=201;d=228;swing=50;rotate=0;type1=3;type2=0"},
    {"Fast Stutter", "division=13;length=16;width=39;attack=1;release=6;mix=100;"
     "a=252;b=228;c=252;d=237;swing=52;rotate=0;type1=0;type2=0"},
    {"Half Moon", "division=4;length=8;width=100;attack=84;release=153;mix=85;"
     "a=27;b=228;c=27;d=228;swing=50;rotate=0;type1=0;type2=0"},
    {"Ghost Notes", "division=10;length=16;width=68;attack=7;release=31;mix=78;"
     "a=208;b=209;c=200;d=209;swing=57;rotate=2;type1=0;type2=1"},
    {"Wide Pulse", "division=10;length=16;width=82;attack=3;release=16;mix=100;"
     "a=217;b=201;c=217;d=198;swing=54;rotate=0;type1=0;type2=2"},
    {"Deep Breaths", "division=7;length=8;width=42;attack=85;release=5;mix=100;"
     "a=210;b=198;c=210;d=198;swing=50;rotate=0;type1=0;type2=3"},
    {"Soft Shimmer", "division=9;length=12;width=100;attack=22;release=45;mix=100;"
     "a=217;b=182;c=121;d=182;swing=50;rotate=0;type1=1;type2=4"},
    {"Soft Dip", "division=10;length=8;width=37;attack=56;release=6;mix=82;"
     "a=145;b=66;c=145;d=66;swing=58;rotate=0;type1=0;type2=5"},
};

struct Family
{
    std::string_view id;
    std::span<const FxFactoryPreset> presets;
};
constexpr Family kFamilies[] = {
    {"chorus", kChorus},         {"flanger", kFlanger},       {"phaser", kPhaser},       {"eq2", kEq2},
    {"filter", kFilter},         {"delay", kDelay},           {"reverb", kReverb},       {"lofi", kLofi},
    {"distortion", kDistortion}, {"compressor", kCompressor}, {"ducker", kDucker},       {"vpitch", kVpitch},
    {"imager", kImager},         {"freqshift", kFreqShift},   {"resonator", kResonator},     {"pingpong", kPingpong},
    {"trancegate", kTranceGate},
    {"dynamiceq", kDynamicEq},
};

// The options the model keeps (FxEdits fxOptionValue's keys) that a preset carries (a performance control such as
// KILL INPUT has EffectOptionDef::inPreset false: out of the payload, and a preset load resets it to its default).
bool presetOption(const fx::EffectOptionDef& o) noexcept
{
    return o.inPreset && (o.key == "type1" || o.key == "type2" || o.key == "sync" || o.key == "lookAhead");
}

const fx::EffectParamSet* setOf(const model::EffectSlot& s, int slot) noexcept
{
    const auto id = engine::fxbank::effectIdOf(s.type);
    return id.empty() || s.type == model::EffectType::Plugin ? nullptr : fx::effectParams(id, fxSlotBit(slot));
}

fx::Grid gridOf(const fx::EffectParamDef& d, bool sync) noexcept
{
    return sync && fx::hasSync(d.family) ? d.sync : d.free;
}

void setOption(model::EffectSlot& s, std::string_view key, int v) noexcept
{
    if (key == "type1")
        s.type1 = v;
    else if (key == "type2")
        s.type2 = v;
    else if (key == "sync")
        s.sync = v != 0;
    else if (key == "lookAhead")
        s.lookAhead = v != 0;
}

struct Pair
{
    std::string_view key, value;
};
// "a=1;b=2" → pairs; nullopt when a part is not key=value.
std::optional<std::vector<Pair>> pairsOf(std::string_view text)
{
    std::vector<Pair> out;
    while (! text.empty())
    {
        const auto end = text.find(';');
        const auto part = text.substr(0, end);
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
        if (part.empty())
            continue;
        const auto eq = part.find('=');
        if (eq == std::string_view::npos || eq == 0)
            return std::nullopt;
        out.push_back({part.substr(0, eq), part.substr(eq + 1)});
    }
    return out;
}

std::optional<int> intOf(std::string_view v) noexcept
{
    int out = 0;
    const auto r = std::from_chars(v.data(), v.data() + v.size(), out);
    if (r.ec != std::errc{} || r.ptr != v.data() + v.size())
        return std::nullopt;
    return out;
}

model::PresetMark markOf(const model::EffectSlot& s, int slot, const std::string& name, model::PresetOrigin origin)
{
    model::PresetMark m;
    m.name = name;
    m.origin = origin;
    m.snapshot = fxPresetPayload(s, slot);
    return m;
}
} // namespace

std::string_view fxPresetFamily(model::EffectType t) noexcept
{
    if (t == model::EffectType::SendDelay)
        return "delay"; // the insert and the bus DELAY share their presets
    if (t == model::EffectType::Plugin)
        return {};
    return engine::fxbank::effectIdOf(t);
}

std::span<const FxFactoryPreset> fxFactoryPresets(std::string_view family) noexcept
{
    for (const auto& f : kFamilies)
        if (f.id == family)
            return f.presets;
    return {};
}

std::string fxPresetPayload(const model::EffectSlot& s, int slot)
{
    const auto* set = setOf(s, slot);
    if (set == nullptr)
        return {};
    std::string out(kHead);
    out += ";effect=";
    out += fxPresetFamily(s.type);
    for (const auto& o : set->options)
        if (presetOption(o))
            out += ";" + std::string(o.key) + "=" + std::to_string(fxOptionValue(s, o.key));
    for (const auto& d : set->params)
        if (d.k >= 0 && d.k < base::kEffectKnobs)
        {
            const double fallback = static_cast<double>(fx::defaultFor(d, fxSlotBit(slot)));
            const float value = static_cast<float>(s.knob(d.k, fallback));
            out += ";" + std::string(d.key) + "=" + std::to_string(fx::stepIndex(value, gridOf(d, s.sync)));
        }
    return out;
}

base::Result<model::EffectSlot> withFxPreset(const model::EffectSlot& now, std::string_view payload, int slot,
                                             int track, bool factory)
{
    using R = base::Result<model::EffectSlot>;
    const auto* set = setOf(now, slot);
    if (set == nullptr)
        return R::failure("This slot holds no effect with presets");
    if (payload.substr(0, kHead.size()) == kHead) // a factory payload has no head
    {
        payload.remove_prefix(kHead.size());
        if (! payload.empty() && payload.front() != ';')
            return R::failure("The preset is of an unknown kind");
    }
    auto pairs = pairsOf(payload);
    if (! pairs)
        return R::failure("The preset is damaged");
    std::vector<Pair> values;
    for (const auto& p : *pairs)
    {
        if (p.key == "effect")
        {
            if (p.value != fxPresetFamily(now.type))
                return R::failure("The preset is for another effect");
            continue;
        }
        values.push_back(p);
    }
    model::EffectSlot s = now;
    applyFxDefaults(s, now.type, slot);
    const int ownSource = now.type1;
    // Options first: SYNC picks the grid the time and rate knobs are read on.
    for (const auto& p : values)
        for (const auto& o : set->options)
            if (o.key == p.key && presetOption(o))
            {
                const auto v = intOf(p.value);
                if (! v)
                    return R::failure("The preset is damaged");
                int value = *v;
                if (! o.enumLabels.empty())
                    value = std::clamp(value, 0, static_cast<int>(o.enumLabels.size()) - 1);
                setOption(s, o.key, value);
            }
    if (now.type == model::EffectType::Ducker && fxSlotBit(slot) == fx::kSlotInsert)
        s.type1 = ownSource; // the SOURCE stays the slot's
    for (const auto& p : values)
        for (const auto& d : set->params)
            if (d.key == p.key && d.k >= 0 && d.k < base::kEffectKnobs)
            {
                if (factory && d.key == "mix" && fxSlotBit(slot) == fx::kSlotSend)
                    continue; // FX-092: send effects stay fully wet
                const auto v = intOf(p.value);
                if (! v)
                    return R::failure("The preset is damaged");
                const auto g = gridOf(d, s.sync);
                const int step = std::clamp(*v, g.lo, g.hi - 1);
                const double value = static_cast<double>(fx::valueOfStep(step, g));
                writeFxKnob(s, set, fxSlotBit(slot), d.k, value);
            }
    (void)track; // the slot's track: a DUCKER's own SOURCE is already in `now`
    return s;
}

bool fxAtDefaults(const model::EffectSlot& s, int slot, int track)
{
    model::EffectSlot defaults;
    defaults.type = s.type;
    defaults.type1 = s.type1; // preserve the Ducker's source when comparing to INIT
    const auto init = withFxPreset(defaults, {}, slot, track, false);
    return init && fxPresetPayload(init.value(), slot) == fxPresetPayload(s, slot);
}

bool fxPresetModified(const model::EffectSlot& s, int slot)
{
    if (s.preset.name.empty() || s.preset.origin == model::PresetOrigin::None)
        return false;
    return s.preset.snapshot != fxPresetPayload(s, slot);
}

bool loadFxPreset(edit::CommandBus& bus, int slot, int scene, int track, std::string_view payload,
                  const std::string& name, model::PresetOrigin origin, std::string* why)
{
    const auto& now = fxSlotOf(bus.project(), slot, scene, track);
    auto next = withFxPreset(now, payload, slot, track, origin == model::PresetOrigin::Factory);
    if (! next)
    {
        if (why != nullptr)
            *why = next.error().message;
        return false;
    }
    auto s = std::move(next.value());
    s.preset = markOf(s, slot, name, origin);
    return commitFxSlot(bus, slot, scene, track, std::move(s), "LOAD PRESET");
}

bool initFxPreset(edit::CommandBus& bus, int slot, int scene, int track)
{
    return loadFxPreset(bus, slot, scene, track, {}, "INIT", model::PresetOrigin::Init);
}

bool markFxPreset(edit::CommandBus& bus, int slot, int scene, int track, const std::string& name,
                  model::PresetOrigin origin)
{
    auto s = fxSlotOf(bus.project(), slot, scene, track);
    if (setOf(s, slot) == nullptr)
        return false;
    s.preset = markOf(s, slot, name, origin);
    return commitFxSlot(bus, slot, scene, track, std::move(s), "SAVE PRESET");
}
} // namespace domain
