// MIDI FX definitions (ported from tristantinus's SP-16 APP, its own code): see MidiFx.h.
#include "params/MidiFx.h"

#include "model/Track.h"

#include "base/Compiler.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>

namespace params::midifx
{
static_assert(kSlots == model::kMidiFxSlots && kValues == model::kMidiFxValues);

namespace
{
constexpr std::array<double, kSyncCount> kSyncSteps {0.5, 2.0 / 3.0, 0.75, 1.0, 4.0 / 3.0, 1.5, 2.0, 8.0 / 3.0, 3.0, 4.0,
                                                     16.0 / 3.0, 6.0, 8.0};
constexpr std::array<std::string_view, kSyncCount> kSyncNames {"1/32", "1/16T", "1/32D", "1/16", "1/8T", "1/16D", "1/8",
                                                               "1/4T", "1/8D", "1/4", "1/2T", "1/4D", "1/2"};
constexpr std::array<double, kGateFixedCount> kFixedSteps {0.25, 0.5, 2.0 / 3.0, 1.0, 4.0 / 3.0, 2.0, 8.0 / 3.0, 4.0, 8.0, 16.0};
constexpr std::array<std::string_view, kGateFixedCount> kFixedNames {"1/64", "1/32", "1/16T", "1/16", "1/8T",
                                                                     "1/8",  "1/4T", "1/4",   "1/2",  "1 BAR"};
constexpr std::array<std::string_view, 2> kOnOff {"OFF", "ON"};
constexpr std::array<std::string_view, 2> kGateModes {"SCALE", "FIXED"};
constexpr std::array<std::string_view, 2> kShiftModes {"TICK", "MS"};
constexpr std::array<std::string_view, 2> kOrders {"SORT", "PLAYED"};
constexpr std::array<std::string_view, 6> kArpModes {"UP", "DOWN", "UP-DN", "RANDOM", "PLAYED", "ALT 2"};
constexpr std::array<std::string_view, 9> scales {"KEY", "MAJOR", "MINOR", "DORIAN", "MIXOLYDIAN", "PENTA MAJ", "PENTA MIN", "BLUES", "HARM MIN"};
constexpr std::array<std::string_view, 13> roots {"KEY", "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
constexpr std::array<std::string_view, 3> snap {"NEAREST", "UP", "DOWN"};
constexpr std::array<std::string_view, 4> strums {"UP", "DOWN", "ALTERNATE", "RANDOM"};
constexpr std::array<std::string_view, 11> stretch {"25%", "33%", "50%", "66%", "75%", "100%", "125%", "150%", "200%", "300%", "400%"};
constexpr std::array<std::string_view, 2> kSpans {"NOTE", "STEP"};
constexpr std::array<std::string_view, 3> kRamps {"DOWN", "FLAT", "UP"};
constexpr std::array<std::string_view, 3> kGrids {"1/32", "1/16", "1/8"};
constexpr std::array<std::string_view, 4> kGrooves {"SWING", "LAID BACK", "SHUFFLE", "DRUNK"};

Def make(Type t, std::string_view tree, std::string_view name, std::string_view row, std::initializer_list<Value> v)
{
    Def d;
    d.type = t;
    d.treeName = tree;
    d.name = name;
    d.rowName = row;
    d.count = static_cast<int>(v.size());
    std::copy(v.begin(), v.end(), d.values.begin());
    return d;
}

const std::array<Def, kTypes>& table()
{
    static const std::array<Def, kTypes> defs {
        make(Type::Gate, "Gate", "GATE", "GATE",
             {{"LENGTH", 10, 400, 100}, {"MODE", 0, 1, 0, kGateModes}, {"FIXED", 0, kGateFixedCount - 1, 3, kFixedNames}}),
        make(Type::Velocity, "Velocity", "VELOCITY", "VELOCITY",
             {{"RATE", 0, 200, 100}, {"OFFSET", -127, 127, 0}, {"RANDOM", 0, 127, 0}, {"CURVE", -100, 100, 0}}),
        make(Type::Shift, "Shift", "SHIFT", "SHIFT",
             {{"MODE", 0, 1, 0, kShiftModes}, {"TICKS", -24, 24, 0}, {"TIME", -250, 250, 0}}),
        make(Type::Echo, "NoteEcho", "NOTE ECHO", "ECHO",
             {{"REPEATS", 1, 16, 3},
              {"TIME", 0, kSyncCount - 1, 6, kSyncNames},
              {"FEEDBACK", 0, 100, 25},
              {"PITCH", -12, 12, 0},
              {"GATE", 10, 200, 100},
              {"SCALE", 0, 1, 0, kOnOff},
              {"SYNC", 0, 1, 1, kOnOff},
              {"TIME MS", 10, 2000, 250}}),
        make(Type::Arp, "Arp", "ARP", "ARP",
             {{"MODE", 0, 5, 0, kArpModes},
              {"RATE", 0, kSyncCount - 1, 3, kSyncNames},
              {"OCTAVES", 1, 4, 1},
              {"GATE", 10, 200, 50},
              {"LATCH", 0, 1, 0, kOnOff},
              {"ORDER", 0, 1, 0, kOrders}}),
        make(Type::Ratchet, "Ratchet", "RATCHET", "RATCHET",
             {{"REPEATS", 2, 8, 3},
              {"SPAN", 0, 1, 0, kSpans},
              {"RAMP", 0, 2, 1, kRamps},
              {"PROBABILITY", 0, 100, 100},
              {"GATE", 10, 100, 50}}),
        make(Type::Swing, "Swing", "SWING", "SWING",
             {{"SWING", 50, 75, 58}, {"GRID", 0, 2, 1, kGrids}, {"GROOVE", 0, 3, 0, kGrooves}, {"DRUNK", 0, 12, 4}}),
        make(Type::Pitch, "Pitch", "PITCH", "PITCH",
             {{"TRANSPOSE", -24, 24, 0}, {"SCALE", 0, 1, 0, kOnOff}, {"RANDOM", 0, 12, 0}}),
        make(Type::Harmonize, "Harmonize", "HARMONIZER", "HARM",
             {{"VOICE 1", -14, 14, 2}, {"VOICE 2", -14, 14, 4}, {"VOICE 3", -14, 14, 0},
              {"SCALE", 0, 1, 1, kOnOff}, {"LEVEL", 10, 100, 80}, {"DRY", 0, 1, 1, kOnOff}}),
        make(Type::Quantize, "Quantize", "QUANTIZER", "QUANT",
             {{"SCALE", 0, 8, 0, scales}, {"ROOT", 0, 12, 0, roots}, {"MODE", 0, 2, 0, snap}}),
        make(Type::Strum, "Strum", "STRUM", "STRUM",
             {{"TIME", 0, 250, 30}, {"DIRECTION", 0, 3, 0, strums}, {"RAMP", -40, 40, 0}}),
        make(Type::Humanize, "Humanize", "HUMANIZE", "HUMAN",
             {{"TIMING", 0, 30, 8}, {"VELOCITY", 0, 40, 10}, {"LENGTH", 0, 50, 0}}),
        make(Type::Chance, "Chance", "CHANCE", "CHANCE", {{"CHANCE", 0, 100, 75}, {"EVERY", 1, 8, 1}}),
        make(Type::Stack, "Stack", "UNISON", "UNISON", {{"UNISON", 1, 8, 2}, {"OCTAVER", -10, 10, 0},
             {"HARMONY 1", -99, 99, 0}, {"HARMONY 2", -99, 99, 0}}),
        make(Type::Play, "PlayFx", "PLAY FX", "PLAY FX", {{"STRETCH", 0, 10, normalStretch, stretch},
             {"CLOCK", -480, 480, 0}, {"GATE", 0, 200, 100}, {"VEL OFFSET", -127, 127, 0}}),
        make(Type::Delay, "MidiDelay", "MIDI DELAY", "DELAY", {{"CLOCKS", 1, 1920, 120}, {"LEVEL", 0, 127, 96},
             {"REPEATS", 1, 16, 3}, {"FB VEL", -127, 127, -15}, {"FB NOTE", -24, 25, 0}, {"FB GATE", -100, 100, 0},
             {"FB CLOCK", -100, 100, 0}}),
        make(Type::Grid, "GridGroove", "GRID GROOVE", "GRID", {{"STEP", 1, 16, 1}, {"NOTE", -99, 99, 0},
             {"CLOCK", -60, 60, 0}, {"GATE", -120, 120, 0}, {"VELOCITY", -127, 127, 0}}),
    };
    return defs;
}

int put(char* buf, int size, const char* fmt, ...) noexcept APP_PRINTF_FORMAT(3, 4);
int put(char* buf, int size, const char* fmt, ...) noexcept
{
    if (size <= 0)
        return 0;
    std::va_list args;
    va_start(args, fmt);
    const int n = std::vsnprintf(buf, static_cast<std::size_t>(size), fmt, args);
    va_end(args);
    return n < 0 ? 0 : (n < size ? n : size - 1);
}

int putName(char* buf, int size, std::string_view s) noexcept
{
    return put(buf, size, "%.*s", static_cast<int>(s.size()), s.data());
}
} // namespace

double syncSteps(int i) noexcept { return kSyncSteps[static_cast<std::size_t>(std::clamp(i, 0, kSyncCount - 1))]; }
std::string_view syncName(int i) noexcept { return kSyncNames[static_cast<std::size_t>(std::clamp(i, 0, kSyncCount - 1))]; }
double gateFixedSteps(int i) noexcept
{
    return kFixedSteps[static_cast<std::size_t>(std::clamp(i, 0, kGateFixedCount - 1))];
}

std::span<const Def> all() noexcept { return table(); }

const Def* def(Type t) noexcept { return def(static_cast<int>(t)); }

const Def* def(int type) noexcept
{
    return type >= 1 && type <= kTypes ? &table()[static_cast<std::size_t>(type - 1)] : nullptr;
}

const Def* byTreeName(std::string_view name) noexcept
{
    for (const auto& d : table())
        if (d.treeName == name)
            return &d;
    return nullptr;
}

Values defaults(Type t) noexcept
{
    Values v {};
    if (const auto* d = def(t))
        for (int k = 0; k < d->count; ++k)
            v[static_cast<std::size_t>(k)] = d->values[static_cast<std::size_t>(k)].def;
    return v;
}

int clampValue(Type t, int k, int v) noexcept
{
    const auto* d = def(t);
    if (d == nullptr || k < 0 || k >= d->count)
        return 0;
    const auto& p = d->values[static_cast<std::size_t>(k)];
    return std::clamp(v, p.lo, p.hi);
}

bool shown(Type t, int k, const Values& v) noexcept
{
    const auto* d = def(t);
    if (d == nullptr || k < 0 || k >= d->count)
        return false;
    switch (t)
    {
        case Type::Gate: return k == gate::Mode || (k == gate::Length ? v[gate::Mode] == 0 : v[gate::Mode] == 1);
        case Type::Shift: return k == shift::Mode || (k == shift::Ticks ? v[shift::Mode] == 0 : v[shift::Mode] == 1);
        case Type::Echo: return k == echo::Time ? v[echo::Sync] != 0 : (k == echo::Ms ? v[echo::Sync] == 0 : true);
        case Type::Swing: return k != swing::Drunk || v[swing::Groove] == 3;
        default: return true;
    }
}

int format(char* buf, int size, Type t, int k, int v) noexcept
{
    const auto* d = def(t);
    if (d == nullptr || k < 0 || k >= d->count)
        return put(buf, size, "%s", "");
    const auto& p = d->values[static_cast<std::size_t>(k)];
    if (! p.names.empty())
        return putName(buf, size, p.names[static_cast<std::size_t>(std::clamp(v, p.lo, p.hi) - p.lo)]);
    if (t == Type::Delay && k == 4 && v == 25)
        return putName(buf, size, "RANDOM");
    if ((t == Type::Humanize || t == Type::Strum) && k == 0)
        return put(buf, size, "%dms", v);
    const bool percent = (t == Type::Harmonize && k == 4) || (t == Type::Chance && k == 0) ||
                         (t == Type::Play && k == 2) || (t == Type::Humanize && k == 2) ||
                         (t == Type::Delay && k == 5) || (t == Type::Gate && k == gate::Length) || (t == Type::Velocity && k == velocity::Rate) ||
                         (t == Type::Echo && (k == echo::Feedback || k == echo::Gate)) ||
                         (t == Type::Arp && k == arp::Gate) ||
                         (t == Type::Ratchet && (k == ratchet::Prob || k == ratchet::Gate)) ||
                         (t == Type::Swing && k == swing::Amount);
    const bool signedValue = (t == Type::Velocity && (k == velocity::Offset || k == velocity::Curve)) ||
                             (t == Type::Shift && k == shift::Ticks) || (t == Type::Echo && k == echo::Pitch) ||
                             (t == Type::Pitch && k == pitch::Transpose);
    if (percent)
        return put(buf, size, "%d%%", v);
    if (t == Type::Shift && k == shift::Ms)
        return put(buf, size, "%+dms", v);
    if (t == Type::Echo && k == echo::Ms)
        return put(buf, size, "%dms", v);
    return signedValue ? put(buf, size, "%+d", v) : put(buf, size, "%d", v);
}

int summary(char* buf, int size, Type t, const Values& v) noexcept
{
    switch (t)
    {
        case Type::Gate:
            return v[gate::Mode] != 0 ? putName(buf, size, kFixedNames[static_cast<std::size_t>(
                                                               std::clamp(v[gate::Fixed], 0, kGateFixedCount - 1))])
                                      : put(buf, size, "%d%%", v[gate::Length]);
        case Type::Velocity: return put(buf, size, "%d%%", v[velocity::Rate]);
        case Type::Shift:
            return v[shift::Mode] != 0 ? put(buf, size, "%+dms", v[shift::Ms]) : put(buf, size, "%+d", v[shift::Ticks]);
        case Type::Echo: return put(buf, size, "x%d", v[echo::Repeats]);
        case Type::Arp: return putName(buf, size, kArpModes[static_cast<std::size_t>(std::clamp(v[arp::Mode], 0, 5))]);
        case Type::Ratchet: return put(buf, size, "x%d", v[ratchet::Repeats]);
        case Type::Swing: return put(buf, size, "%d%%", v[swing::Amount]);
        case Type::Pitch: return put(buf, size, "%+d%s", v[pitch::Transpose], v[pitch::Random] != 0 ? "~" : "");
        case Type::Harmonize: return put(buf, size, "%+d %+d %+d", v[0], v[1], v[2]);
        case Type::Stack: return put(buf, size, "x%d", v[0]);
        case Type::Grid: return put(buf, size, "STEP %d", v[0]);
        case Type::Delay: return put(buf, size, "x%d", v[2]);
        case Type::Chance:
        case Type::Play:
        case Type::Humanize:
        case Type::Strum:
        case Type::Quantize: return format(buf, size, t, 0, v[0]);
        case Type::None: break;
    }
    return put(buf, size, "%s", "");
}
} // namespace params::midifx
