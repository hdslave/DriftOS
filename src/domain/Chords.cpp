#include "domain/Chords.h"

#include "domain/ModelSlots.h"
#include "domain/StepChord.h"
#include "edit/CommandBus.h"
#include "edit/SetValue.h"
#include "model/Project.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <set>

namespace domain::chords
{
namespace
{
constexpr std::array names{"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
int pc(int key)
{
    return (key % 12 + 12) % 12;
}
bool has(const Keys& keys, int key)
{
    return std::find(keys.begin(), keys.end(), key) != keys.end();
}
bool tone(const Keys& keys, int key)
{
    return std::any_of(keys.begin(), keys.end(), [key](int k) { return pc(k) == pc(key); });
}
const char* quality(const Keys& keys, int root)
{
    const auto t = [&](int n) { return tone(keys, root + n); };
    if (! t(0))
        return nullptr;
    if (t(3) && t(6))
        return t(10) ? "m7b5" : t(9) ? "dim7" : "dim";
    if (t(4) && t(8) && ! t(7))
        return "aug";
    if (! t(7))
        return nullptr;
    if (! t(3) && ! t(4))
        return t(5) ? (t(10) ? "7sus4" : "sus4") : t(2) ? "sus2" : nullptr;
    if (t(4) && t(10) && t(1) != t(3) && ! t(2) && ! t(5) && ! t(6) && ! t(8) && ! t(9) && ! t(11))
        return t(1) ? "7b9" : "7#9";
    if (t(3) == t(4) || (t(10) && t(11)) || t(1) || t(8))
        return nullptr;
    const bool minor = t(3);
    if (t(11))
        return t(2) ? (minor ? "mMaj9" : "maj9") : (minor ? "mMaj7" : "maj7");
    if (t(10))
    {
        if (t(9))
            return minor ? "m13" : "13";
        if (t(5))
            return minor ? "m11" : "11";
        return t(2) ? (minor ? "m9" : "9") : (minor ? "m7" : "7");
    }
    if (t(9))
        return t(2) ? (minor ? "m6/9" : "6/9") : (minor ? "m6" : "6");
    if (t(6))
        return minor ? "m(add#11)" : "(add#11)";
    if (t(2))
        return minor ? "m(add9)" : "(add9)";
    return minor ? "m" : "";
}

// Keep both outside voices. Prefer new guide tones and other distinct classes to octave doubles.
void resize(Keys& keys, int root, int target)
{
    if (target == 0)
        return;
    if (target < static_cast<int>(keys.size()))
    {
        Keys keep{keys.front(), keys.back()};
        for (int pass = 0; pass < 3; ++pass)
            for (int k : keys)
            {
                const int n = pc(k - root);
                const bool guide = n == 3 || n == 4 || n == 10 || n == 11;
                if (static_cast<int>(keep.size()) < target && ! has(keep, k) &&
                    (pass == 2 || (! tone(keep, k) && (pass == 1 || guide))))
                    keep.push_back(k);
            }
        keys = std::move(keep);
    }
    while (static_cast<int>(keys.size()) < target)
    {
        int best = -1, score = -10000;
        const int low = keys.front(), high = keys.back();
        for (int k = 0; k <= 127; ++k)
        {
            if (! tone(keys, k) || has(keys, k))
                continue;
            int gap = 128;
            for (int x : keys)
                gap = std::min(gap, std::abs(x - k));
            const int value = std::min(12, gap) * 3 - std::max({0, low - k, k - high}) - (k < low ? 10 : 0);
            if (value > score)
                best = k, score = value;
        }
        if (best < 0)
            break;
        keys.insert(std::lower_bound(keys.begin(), keys.end(), best), best);
    }
    std::sort(keys.begin(), keys.end());
}

bool valid(const Keys& keys, int strum)
{
    return ! keys.empty() && keys.size() <= base::kMidiNotesPerStep && keys.front() >= 0 && keys.back() <= 127 &&
           std::is_sorted(keys.begin(), keys.end()) && std::adjacent_find(keys.begin(), keys.end()) == keys.end() &&
           strum >= -model::kMaxStrum && strum <= model::kMaxStrum;
}

std::string_view take(std::string_view& s, char delimiter)
{
    const auto pos = s.find(delimiter);
    const auto prefix = s.substr(0, pos);
    s = pos == s.npos ? std::string_view{} : s.substr(pos + 1);
    return prefix;
}

// Two matching rows of triads and sevenths, each ending on the octave.
Bank scaleBank(const char* title, int tonic, std::array<int, 7> scale, int firstVoices = 3)
{
    const auto note = [&](int degree) { return tonic + scale[degree % 7] + 12 * (degree / 7); };
    Bank bank{title, "DriftOS - Scales", {}};
    for (int voices = firstVoices; voices <= 4; ++voices)
        for (int i = 0; i < 8; ++i)
        {
            Shape pad;
            pad.root = pc(note(i));
            for (int j = 0; j < voices; ++j)
                pad.keys.push_back(note(i + 2 * j));
            bank.pads.push_back(std::move(pad));
        }
    return bank;
}

std::vector<Bank> factoryBanks()
{
    auto first = scaleBank("First light", 48, {0, 2, 4, 5, 7, 9, 11}, 4);
    first.category = "DriftOS";
    std::vector<Bank> banks;
    banks.push_back(std::move(first));
    banks.push_back(scaleBank("G major", 43, {0, 2, 4, 5, 7, 9, 11}));
    banks.push_back(scaleBank("A minor", 45, {0, 2, 3, 5, 7, 8, 10}));
    banks.push_back(scaleBank("C Dorian", 48, {0, 2, 3, 5, 7, 9, 10}));
    banks.push_back(scaleBank("F# Phrygian", 42, {0, 1, 3, 5, 7, 8, 10}));
    banks.push_back(scaleBank("D Lydian", 50, {0, 2, 4, 6, 7, 9, 11}));
    banks.push_back(scaleBank("C Mixolydian", 48, {0, 2, 4, 5, 7, 9, 10}));
    banks.push_back(scaleBank("E Locrian", 52, {0, 1, 3, 5, 6, 8, 10}));

    // Progressions use the lower eight pads, leaving the upper rows for kept voicings.
    banks.push_back({"Velvet", "DriftOS - Soul",
                     {{{48, 55, 59, 62, 64}, 0, {}}, {{47, 54, 57, 62, 66}, 11, {}},
                      {{40, 52, 56, 59, 62}, 4, {}}, {{45, 52, 55, 59, 60}, 9, {}},
                      {{41, 48, 52, 55, 57}, 5, {}}, {{40, 47, 50, 54, 55}, 4, {}},
                      {{38, 45, 48, 52, 53}, 2, {}}, {{43, 50, 53, 59, 64}, 7, {}}}});
    banks.push_back({"Afterglow", "DriftOS - House",
                     {{{41, 48, 51, 56, 60}, 5, {}}, {{44, 51, 55, 60, 63}, 8, {}},
                      {{46, 53, 56, 60, 61}, 10, {}}, {{48, 55, 58, 62, 63}, 0, {}},
                      {{49, 56, 60, 63, 65}, 1, {}}, {{51, 58, 61, 65, 67}, 3, {}},
                      {{43, 49, 53, 58}, 7, {}}, {{48, 55, 58, 64}, 0, {}}}});
    banks.push_back({"Suspended", "DriftOS - Ambient",
                     {{{50, 57, 64, 69}, 2, {}}, {{48, 55, 62, 67}, 0, {}},
                      {{43, 50, 57, 62}, 7, {}}, {{45, 52, 59, 64}, 9, {}},
                      {{50, 57, 62, 67}, 2, {}}, {{48, 55, 60, 65}, 0, {}},
                      {{43, 50, 55, 60}, 7, {}}, {{45, 52, 57, 62}, 9, {}}}});
    banks.push_back({"Turnaround", "DriftOS - Blues",
                     {{{48, 52, 55, 58}, 0, {}}, {{41, 48, 51, 57}, 5, {}},
                      {{48, 52, 55, 58, 62}, 0, {}}, {{42, 48, 51, 57}, 6, {}},
                      {{43, 48, 52, 58}, 0, {}}, {{45, 49, 52, 55}, 9, {}},
                      {{38, 45, 48, 54, 64}, 2, {}}, {{43, 50, 53, 59, 69}, 7, {}}}});
    return banks;
}

bool allowed(const model::Track& track, const Keys& keys, int strum)
{
    if (! valid(keys, strum) || track.isFrozen() || ! model::playsSteps(track.type) ||
        (track.usesAs1() && keys.size() > 1 && ! strum))
        return false;
    if (track.type != model::TrackType::Sample)
        return true;
    return track.playback.stretch == model::StretchMode::Off &&
           (keys.front() - 60) * 100 + track.playback.pitchCents >= -2400 &&
           (keys.back() - 60) * 100 + track.playback.pitchCents <= 2400;
}
bool validTarget(TrackPattern at)
{
    return at.track >= 0 && at.track < base::kTracks && at.scene >= 0 && at.scene < base::kScenes && at.pattern >= 0 &&
           at.pattern < base::kPatterns;
}
} // namespace

std::string pitch(int key)
{
    return names[pc(key)] + std::to_string(key / 12);
}

int rootOf(const Shape& s)
{
    if (s.root >= 0)
        return pc(s.root);
    if (s.keys.empty())
        return 0;
    for (const int k : s.keys)
        if (tone(s.keys, k + 7) && (tone(s.keys, k + 3) || tone(s.keys, k + 4)))
            return pc(k);
    return pc(s.keys.front());
}

std::string symbol(const Shape& s)
{
    if (s.keys.empty())
        return "Empty";
    if (! s.name.empty())
        return s.name;
    const int bass = s.keys.front();
    if (s.keys.size() == 1)
        return pitch(bass);
    if (s.keys.size() == 2)
        return pitch(bass) + " + " + pitch(s.keys.back());
    const int root = rootOf(s);
    const auto* suffix = quality(s.keys, root);
    if (! suffix)
        return "Custom";
    std::string label = names[root];
    label += suffix;
    if (pc(bass) != root)
        label += std::string("/") + names[pc(bass)];
    return label;
}

Result build(Shape played, Controls c)
{
    auto& keys = played.keys;
    std::sort(keys.begin(), keys.end());
    if (! valid(keys, c.strum) || c.extend < 0 || c.extend >= static_cast<int>(extensions.size()) || c.voices < 0 ||
        c.voices == 1 || c.voices > base::kMidiNotesPerStep || c.invert < -7 || c.invert > 7 || c.transpose < -24 ||
        c.transpose > 24 || c.spread < 0 || c.spread >= static_cast<int>(spreads.size()))
        return {{}, "Select 1-8 distinct notes"};
    const int root = rootOf(played);
    int baseKey = keys.front() + pc(root - keys.front());
    const auto t = [&](int n) { return tone(keys, root + n); };
    const auto add = [&](int n)
    {
        if (! t(n))
            keys.push_back(baseKey + n);
    };
    if ((c.extend == 2 && t(11)) || ((c.extend == 3 || c.extend == 6) && t(10)) || // lint-ok: Maj 9
        (c.extend == 12 && t(3)) || (c.extend == 13 && t(4)) || ((c.extend == 14 || c.extend == 15) && (t(3) || t(4))))
        return {{}, "Conflicting third or seventh"};
    switch (c.extend)
    {
    case 1:
        add(9);
        break;
    case 2:
        add(10);
        break;
    case 3:
        add(11);
        break;
    case 4:
        add(14);
        break;
    case 5:
    case 8:
    case 9:
        if (! t(11))
            add(10);
        add(14);
        if (c.extend == 8)
            add(17);
        if (c.extend == 9)
            add(21);
        break;
    case 6:
        add(11);
        add(14);
        break;
    case 7:
        add(9);
        add(14);
        break;
    case 10:
        add(18);
        break;
    case 11:
        add(7);
        break;
    case 12:
        add(4);
        add(7);
        break;
    case 13:
        add(3);
        add(7);
        break;
    case 14:
        add(2);
        add(7);
        break;
    case 15:
        add(5);
        add(7);
        break;
    }
    if (keys.size() > base::kMidiNotesPerStep)
        return {{}, "Extension exceeds eight notes"};
    std::sort(keys.begin(), keys.end());
    const auto original = keys;
    resize(keys, root, c.voices);
    const auto move = [&](std::size_t i, int delta)
    {
        int dest = keys[i] + delta;
        while (has(keys, dest))
            dest += delta > 0 ? 12 : -12;
        keys[i] = dest;
    };
    for (int i = 0; i < std::abs(c.invert); ++i)
    {
        move(c.invert > 0 ? 0 : keys.size() - 1, c.invert > 0 ? 12 : -12);
        std::sort(keys.begin(), keys.end());
    }
    if (keys.size() >= 2)
    {
        if (c.spread == 1)
            move(1, 12);
        if (c.spread == 2)
            move(keys.size() - 2, -12);
        if (c.spread == 3)
            for (std::size_t i = 1; i < keys.size(); i += 2)
                move(i, keys.size() <= 3 ? 24 : 12);
    }
    std::sort(keys.begin(), keys.end());
    for (auto& k : keys)
        k += c.transpose;
    if (! valid(keys, c.strum))
        return {{}, "Out of range - change register"};
    if (c.extend || keys != original)
        played.name.clear();
    played.root = pc(root + c.transpose);
    return {std::move(played), {}};
}

namespace
{
void appendBanks(std::vector<Bank>& out, std::string_view text, std::set<std::string_view>& midiRows, bool midi)
{
    const auto limit = out.size() + 512;
    if (text.starts_with("\xEF\xBB\xBF"))
        text.remove_prefix(3);
    auto header = take(text, '\n');
    if (header.ends_with('\r'))
        header.remove_suffix(1);
    if (header != "DriftOS Chords 1")
        return;
    while (! text.empty() && out.size() < limit)
    {
        auto line = take(text, '\n');
        if (line.ends_with('\r'))
            line.remove_suffix(1);
        if (line.size() > 2048 || (! midi && midiRows.contains(line)))
            continue;
        const auto row = line;
        Bank bank{std::string(take(line, '\t')), std::string(take(line, '\t')), {}};
        if (bank.title.empty() || bank.title.size() > 96 || bank.category.size() > 96)
            continue;
        bool ok = true;
        while (! line.empty() && ok)
        {
            auto pad = take(line, '\t');
            Shape shape;
            shape.name = take(pad, '|');
            auto root = take(pad, '|');
            const auto number = [](std::string_view token, int& n)
            {
                if (token.empty())
                    return false;
                const auto res = std::from_chars(token.data(), token.data() + token.size(), n);
                return res.ec == std::errc{} && res.ptr == token.data() + token.size();
            };
            ok = shape.name.size() <= 32 && number(root, shape.root) && shape.root >= -1 && shape.root < 12;
            while (ok && ! pad.empty())
            {
                int k = 0;
                ok = number(take(pad, ','), k) && k >= 0 && k <= 127 && ! has(shape.keys, k);
                shape.keys.push_back(k);
            }
            std::sort(shape.keys.begin(), shape.keys.end());
            ok &= valid(shape.keys, 0);
            bank.pads.push_back(std::move(shape));
        }
        if (ok && (bank.pads.size() == 8 || bank.pads.size() == base::kPads))
        {
            out.push_back(std::move(bank));
            if (midi)
                midiRows.insert(row);
        }
    }
}
} // namespace

std::vector<Bank> library(std::string_view user, std::string_view midi)
{
    auto out = factoryBanks();
    std::set<std::string_view> midiRows;
    appendBanks(out, midi, midiRows, true);
    appendBanks(out, user, midiRows, false);
    return out;
}

bool write(edit::CommandBus& bus, TrackPattern at, int step, const Keys& keys, int strum, int velocity, double length)
{
    if (! validTarget(at) || step < 0 || step >= base::kStepsPerPattern || velocity < 1 || velocity > 127 ||
        ! std::isfinite(length) || length < 0.25 || length > 64.0)
        return false;
    const auto& scene = bus.project().scenes[at.scene];
    const auto& track = scene.tracks[at.track];
    if (! allowed(track, keys, strum))
        return false;
    auto next = scene.patterns[at.pattern];
    auto& cell = next.cells[at.track][step];
    cell.trig = model::Trig::Full;
    cell.velocity = static_cast<std::uint8_t>(velocity);
    const auto lock = [&](model::LockSlot slot, double value)
    { next.setLock({static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(at.track), slot, value}); };
    for (std::size_t i = 0; i < model::kNoteSlots.size(); ++i)
    {
        lock(model::kNoteSlots[i], i < keys.size() ? keys[i] - (i ? keys.front() : 0) : 0);
        clearOwnValues(next, step, at.track, i); // written as one chord: VELOCITY, LENGTH and start for all
    }
    lock(model::LockSlot::Strum, keys.size() > 1 ? strum : 0);
    lock(model::LockSlot::MidiLength, length);
    if (track.type == model::TrackType::Midi || track.type == model::TrackType::As1)
        lock(model::LockSlot::MidiVelocity, velocity);
    if (next == scene.patterns[at.pattern])
        return true;
    return bus.execute(
        edit::makeSetValue("WRITE CHORD", patternValue(at.scene, at.pattern), std::move(next), edit::Coalesce::No));
}

bool assign(edit::CommandBus& bus, TrackPattern at, const Keys& keys, int strum)
{
    if (! validTarget(at) || keys.empty() || keys.front() > 119)
        return false;
    const auto& track = bus.project().scenes[at.scene].tracks[at.track];
    if (! allowed(track, keys, strum))
        return false;
    auto midi = track.midi;
    midi.notes.fill(0);
    midi.notes[0] = keys.front();
    for (std::size_t i = 1; i < keys.size(); ++i)
        midi.notes[i] = keys[i] - keys.front();
    midi.strum = keys.size() > 1 ? strum : 0;
    midi.sampleChord = track.type == model::TrackType::Sample;
    return bus.execute(
        edit::makeSetValue("TRACK CHORD", midiControlsValue(at.scene, at.track), std::move(midi), edit::Coalesce::No));
}
} // namespace domain::chords
