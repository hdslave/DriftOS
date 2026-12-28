// The model ↔ CBOR mapping of the native format (plan §11.1), generated from model/fields.def:
//   struct            map {tag: value}; a member equal to its default is left out (sparse), unknown tags written back
//   bool/int/enum     integer (bool as CBOR bool)           double/float   float
//   std::string       text                                  optional       absent = none
//   array of scalars  array (all elements)                  array of structs/arrays   map {index: value}, sparse
//   vector            array
// "Default" is the member's default in its struct (MidiTrack::cc1[0] defaults to CC 7, not 0), so a new project is
// a few bytes and a file never stores what a newer build would default differently by accident.
//
// Decoding starts from a default-constructed value and overwrites what the file has. A value of the wrong type or out
// of range keeps the default and adds a warning with its path ("scenes[2].tracks[5].volume"). An enum number the enum
// does not name (model/EnumValues.h; a newer build's added value too) keeps the default as well, except where the enum
// says what a list entry is (a step lock's slot, a remembered effect's type, a guide label's kind): that entry is left
// out, since it has no default to fall back on (a step lock of an unknown slot would play as VOLUME). A MIDI control
// in its fixed slot cannot be left out: one of an unknown mode goes back to its default (off) as a whole. A number
// outside the enum's 8 bits is damage, as for any integer: no build writes one. store::openBundle counts the unknown
// values per chunk, and SAVE says how many of them it replaced by their defaults.
// Unknown tags are kept in the struct's `unknown`. Nothing here throws or fails: a damaged chunk loses what is damaged,
// not the project.
#pragma once

#include "model/EnumValues.h"
#include "model/Reflect.h"
#include "services/store/Cbor.h"
#include "services/store/Pace.h"
#include "services/store/ProjectPluginIds.h"

#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

namespace services::store
{
struct DecodeReport
{
    std::vector<std::string> warnings; // "<path>: <what>" (bounded: the first 200)
    int unknownFields = 0;             // tags this build does not know (kept, written back)
    int unknownValues = 0;             // enum numbers this build does not name (warned): the default kept or the entry left out
    int damaged = 0;                   // every other warning, past the first 200 too
    // Invalid identifiers and the ones already handled by a nested entry.
    int entryKinds = 0, absorbed = 0;
    bool migratedPluginIds = false;
    void warn(const std::string& path, const std::string& what)
    {
        ++damaged;
        add(path, what);
    }
    void unknownValue(const std::string& path, std::int64_t value, bool entryKind)
    {
        ++unknownValues;
        entryKinds += entryKind ? 1 : 0;
        add(path, "unknown value: " + std::to_string(value));
    }
    void leftOut(const std::string& path) { add(path, "left out (it holds an unknown value)"); }
    void resetWhole(const std::string& path) { add(path, "reset (it holds an unknown value)"); }
    void merge(DecodeReport&& part)
    {
        for (auto& w : part.warnings)
            if (warnings.size() < 200)
                warnings.push_back(std::move(w));
        unknownFields += part.unknownFields;
        unknownValues += part.unknownValues;
        damaged += part.damaged;
        entryKinds += part.entryKinds;
        absorbed += part.absorbed;
        migratedPluginIds |= part.migratedPluginIds;
    }

private:
    void add(const std::string& path, const std::string& what)
    {
        if (warnings.size() < 200)
            warnings.push_back(path + ": " + what);
    }
};

namespace codec
{
template <typename T>
struct IsStdArray : std::false_type
{
};
template <typename T, std::size_t N>
struct IsStdArray<std::array<T, N>> : std::true_type
{
};
template <typename T>
struct IsVector : std::false_type
{
};
template <typename T, typename A>
struct IsVector<std::vector<T, A>> : std::true_type
{
};
template <typename T>
struct IsOptional : std::false_type
{
};
template <typename T>
struct IsOptional<std::optional<T>> : std::true_type
{
};

template <typename T>
inline constexpr bool kScalar = std::is_arithmetic_v<T> || std::is_enum_v<T> || std::is_same_v<T, std::string>;

// Enums that only describe the list entry they are in: an unknown number keeps the default there too (a step lock keeps
// its slot and value and changes as REVERT; remembered settings lose only their preset's origin). Any other enum in a
// list entry says what the entry is, and an entry holding an unknown one is left out; a new enum in a list entry is
// that kind until it is listed here.
template <typename T>
inline constexpr bool kDescribesEntry = std::is_same_v<T, model::LockChange> || std::is_same_v<T, model::PresetOrigin>;

// Structs an unknown value of their kind makes meaningless where they cannot be left out (a fixed slot): such a struct
// goes back to its default as a whole. A MIDI control would otherwise keep its number and ACTIVE as a CC7 and send the
// number, clamped (300 as CC 127, a channel mode message), on every step.
template <typename S>
inline constexpr bool kResetsWhole = std::is_same_v<S, model::MidiControl>;

// A default value of T that lives as long as the program (big structs: one heap copy each).
template <typename T>
const T& defaultOf()
{
    static const auto* value = new T {}; // never freed: reachable until exit
    return *value;
}

template <typename T>
cbor::Value encodeValue(const T& v, const T& def);

// Older GENERATE maps omitted WOGGLE at 40%. Keep that meaning for a missing tag in a saved
// generator, and always write the depth when saving one. An absent generator stays plain Euclidean.
inline constexpr int kWoggleTag = 6;
// An element this large (a pattern, a track) is a piece of work of its own to a paced save (Pace.h).
inline constexpr std::size_t kLargePiece = 1024;

// a == b, with a rest offered between the elements of a large array (a scene's patterns are 139 KB).
template <typename T>
bool same(const T& a, const T& b)
{
    if constexpr (IsStdArray<T>::value && sizeof(T) >= kLargePiece)
    {
        for (std::size_t i = 0; i < a.size(); ++i)
        {
            if (! (a[i] == b[i]))
                return false;
            Pace::point(2 * sizeof(a[i]));
        }
        return true;
    }
    else
        return a == b;
}

template <model::Reflected S, int OmitTag = 0>
cbor::Value encodeStruct(const S& s, const S& def)
{
    cbor::Value out(cbor::Map {});
    model::forEachField<S>(
        [&](const auto& field)
        {
            if (OmitTag != 0 && field.tag == OmitTag)
                return;
            const auto& value = s.*(field.member);
            const auto& d = def.*(field.member);
            if (! same(value, d) || (std::is_same_v<S, model::GenerativeSettings> && field.tag == kWoggleTag))
                out.map().emplace_back(field.tag, encodeValue(value, d));
        });
    if constexpr (model::HasUnknown<S>)
        for (const auto& [tag, bytes] : s.unknown.fields)
        {
            if (OmitTag != 0 && tag == OmitTag)
                continue;
            if (auto v = cbor::decode(bytes); v.ok())
                out.map().emplace_back(tag, std::move(v.value()));
        }
    return out;
}

template <typename T>
cbor::Value encodeValue(const T& v, const T& def)
{
    if constexpr (std::is_same_v<T, bool>)
        return cbor::Value(v);
    else if constexpr (std::is_enum_v<T>)
        return cbor::Value(static_cast<long long>(v));
    else if constexpr (std::is_integral_v<T>)
        return cbor::Value(static_cast<long long>(v));
    else if constexpr (std::is_floating_point_v<T>)
        return cbor::Value(static_cast<double>(v));
    else if constexpr (std::is_same_v<T, model::FreezeAudio>)
        return cbor::Value(v.id);
    else if constexpr (std::is_same_v<T, std::string>)
        return cbor::Value(v);
    else if constexpr (IsOptional<T>::value)
    {
        if (! v)
            return cbor::Value(nullptr);
        return encodeValue(*v, def ? *def : defaultOf<typename T::value_type>());
    }
    else if constexpr (IsStdArray<T>::value)
    {
        using E = typename T::value_type;
        if constexpr (kScalar<E>)
        {
            cbor::Value out(cbor::Array {});
            for (std::size_t i = 0; i < v.size(); ++i)
                out.array().push_back(encodeValue(v[i], def[i]));
            return out;
        }
        else
        {
            cbor::Value out(cbor::Map {});
            for (std::size_t i = 0; i < v.size(); ++i)
            {
                if (! (v[i] == def[i]))
                    out.map().emplace_back(static_cast<long long>(i), encodeValue(v[i], def[i]));
                if constexpr (sizeof(E) >= kLargePiece)
                    Pace::point(2 * sizeof(E));
                else
                    Pace::step();
            }
            return out;
        }
    }
    else if constexpr (IsVector<T>::value)
    {
        using E = typename T::value_type;
        cbor::Value out(cbor::Array {});
        for (const auto& e : v)
        {
            out.array().push_back(encodeValue(e, defaultOf<E>()));
            Pace::step();
        }
        return out;
    }
    else
    {
        static_assert(model::Reflected<T>, "a model member type the codec does not know");
        return encodeStruct(v, def);
    }
}

struct Path
{
    std::string text;
    struct Scope
    {
        Path& p;
        std::size_t size;
        ~Scope() { p.text.resize(size); }
    };
    Scope member(std::string_view name)
    {
        const auto size = text.size();
        if (! text.empty())
            text += '.';
        text += name;
        return {*this, size};
    }
    Scope index(std::size_t i)
    {
        const auto size = text.size();
        text += '[' + std::to_string(i) + ']';
        return {*this, size};
    }
};

template <typename T>
void decodeValue(const cbor::Value& in, T& out, Path& path, DecodeReport& report);

template <model::Reflected S>
void decodeStruct(const cbor::Value& in, S& out, Path& path, DecodeReport& report)
{
    if (! in.isMap())
    {
        report.warn(path.text, "not a map (kept the defaults)");
        return;
    }
    if constexpr (std::is_same_v<S, model::GenerativeSettings>)
        if (in.find(kWoggleTag) == nullptr)
            out.woggle = 40;
    const auto fields = [&]
    {
        for (const auto& [key, value] : in.asMap())
        {
            if (! key.isInt())
            {
                report.warn(path.text, "a text key (ignored)");
                continue;
            }
            bool known = false;
            model::forEachField<S>(
                [&](const auto& field)
                {
                    if (known || field.tag != key.asInt())
                        return;
                    known = true;
                    const auto scope = path.member(field.name);
                    // Before eight-voice entry, tag 1 held four notes. Preserve their offsets
                    // without treating the absent upper voices as damage to an old project.
                    if constexpr (std::is_same_v<S, model::MidiTrack>)
                        if (field.tag == 1 && value.isArray() && value.asArray().size() == 4)
                        {
                            auto extended = value;
                            extended.array().resize(out.notes.size(), cbor::Value(std::int64_t{0}));
                            decodeValue(extended, out.notes, path, report);
                            return;
                        }
                    decodeValue(value, out.*(field.member), path, report);
                });
            if (! known)
            {
                ++report.unknownFields;
                if constexpr (model::HasUnknown<S>)
                    out.unknown.fields.emplace_back(key.asInt(), cbor::encode(value));
            }
        }
    };
    if constexpr (kResetsWhole<S>)
    {
        const S before = out; // its default where it is
        const int open = report.entryKinds - report.absorbed;
        fields();
        if (report.entryKinds - report.absorbed != open)
        {
            report.absorbed = report.entryKinds - open;
            out = before;
            report.resetWhole(path.text);
        }
    }
    else
        fields();
    report.migratedPluginIds |= migrateProjectPlugin(out);
}

template <typename T>
void decodeValue(const cbor::Value& in, T& out, Path& path, DecodeReport& report)
{
    if constexpr (std::is_same_v<T, bool>)
    {
        if (in.isBool())
            out = in.asBool();
        else if (in.isInt())
            out = in.asInt() != 0;
        else
            report.warn(path.text, "not a boolean");
    }
    else if constexpr (std::is_enum_v<T>)
    {
        // A damaged identifier is still damage, but falling back to slot 0 or CC7 would turn it into a
        // different live control. Suppress the whole entry just as for an unrecognized 8-bit identifier.
        const auto damaged = [&](const std::string& reason) {
            report.warn(path.text, reason);
            if constexpr (std::is_same_v<T, model::LockSlot> || std::is_same_v<T, model::MidiControlMode> ||
                          std::is_same_v<T, model::EffectType>)
                ++report.entryKinds;
        };
        if (! in.isInt())
        {
            damaged("not an integer");
            return;
        }
        const auto v = in.asInt();
        using U = std::underlying_type_t<T>;
        if (v < static_cast<std::int64_t>(std::numeric_limits<U>::min()) ||
            v > static_cast<std::int64_t>(std::numeric_limits<U>::max()))
        {
            damaged("out of range: " + std::to_string(v));
            return;
        }
        if (! model::namesValue<T>(v))
        {
            report.unknownValue(path.text, v, ! kDescribesEntry<T>);
            return;
        }
        out = static_cast<T>(v);
    }
    else if constexpr (std::is_integral_v<T>)
    {
        if (! in.isInt())
        {
            report.warn(path.text, "not an integer");
            return;
        }
        const auto v = in.asInt();
        if (v < static_cast<std::int64_t>(std::numeric_limits<T>::min()) ||
            v > static_cast<std::int64_t>(std::numeric_limits<T>::max()))
        {
            report.warn(path.text, "out of range: " + std::to_string(v));
            return;
        }
        out = static_cast<T>(v);
    }
    else if constexpr (std::is_floating_point_v<T>)
    {
        if (in.isNumber())
            out = static_cast<T>(in.asDouble());
        else
            report.warn(path.text, "not a number");
    }
    else if constexpr (std::is_same_v<T, model::FreezeAudio>)
        decodeValue(in, out.id, path, report);
    else if constexpr (std::is_same_v<T, std::string>)
    {
        if (in.isText())
            out = in.asText();
        else
            report.warn(path.text, "not text");
    }
    else if constexpr (IsOptional<T>::value)
    {
        if (in.isNull())
            out.reset();
        else
        {
            if (! out)
                out.emplace();
            decodeValue(in, *out, path, report);
        }
    }
    else if constexpr (IsStdArray<T>::value)
    {
        using E = typename T::value_type;
        if constexpr (kScalar<E>)
        {
            if (! in.isArray())
            {
                report.warn(path.text, "not an array");
                return;
            }
            const auto& a = in.asArray();
            if (a.size() != out.size())
                report.warn(path.text, std::to_string(a.size()) + " elements, " + std::to_string(out.size()) +
                                           " expected (the common part is kept)");
            for (std::size_t i = 0; i < a.size() && i < out.size(); ++i)
            {
                const auto scope = path.index(i);
                decodeValue(a[i], out[i], path, report);
            }
        }
        else
        {
            if (! in.isMap())
            {
                report.warn(path.text, "not a map of elements");
                return;
            }
            for (const auto& [key, value] : in.asMap())
            {
                if (! key.isInt() || key.asInt() < 0 || static_cast<std::uint64_t>(key.asInt()) >= out.size())
                {
                    report.warn(path.text, "element index out of range (ignored)");
                    continue;
                }
                const auto i = static_cast<std::size_t>(key.asInt());
                const auto scope = path.index(i);
                decodeValue(value, out[i], path, report);
            }
        }
    }
    else if constexpr (IsVector<T>::value)
    {
        if (! in.isArray())
        {
            report.warn(path.text, "not an array");
            return;
        }
        out.clear();
        out.reserve(in.asArray().size());
        for (std::size_t i = 0; i < in.asArray().size(); ++i)
        {
            out.emplace_back();
            const auto scope = path.index(i); // the file's index (an entry left out before does not shift it)
            const int open = report.entryKinds - report.absorbed;
            const int damage = report.damaged;
            decodeValue(in.asArray()[i], out.back(), path, report);
            if constexpr (std::is_same_v<typename T::value_type, model::StepLock>)
            {
                // A malformed index may already have fallen back to zero. Never move that lock to
                // another step or track. Unknown enum identifiers still follow the policy below.
                const auto& lock = out.back();
                if (lock.track >= base::kTracks || lock.step >= base::kStepsPerPattern)
                    report.warn(path.text, "invalid track or step (lock omitted)");
                if (report.damaged != damage && report.entryKinds - report.absorbed == open)
                {
                    out.pop_back();
                    continue;
                }
            }
            if (report.entryKinds - report.absorbed != open) // one not already in an inner entry left out
            {
                report.absorbed = report.entryKinds - open;
                out.pop_back();
                report.leftOut(path.text);
            }
        }
    }
    else
        decodeStruct(in, out, path, report);
}
} // namespace codec

// A nonzero OmitTag skips that top-level field when its data is stored in another chunk.
template <model::Reflected S, int OmitTag = 0>
cbor::Value toCbor(const S& s)
{
    return codec::encodeStruct<S, OmitTag>(s, codec::defaultOf<S>());
}

template <model::Reflected S>
void fromCbor(const cbor::Value& in, S& out, DecodeReport& report, std::string root = {})
{
    codec::Path path {std::move(root)};
    codec::decodeStruct(in, out, path, report);
}
} // namespace services::store
