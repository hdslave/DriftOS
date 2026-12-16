#include "domain/MidiImport.h"

#include "base/Limits.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "model/BarMode.h"
#include "model/MusicTime.h"
#include "model/Project.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string_view>
#include <vector>

namespace domain
{
namespace
{
using base::Result;
constexpr int kMidiKeys = 128;
constexpr std::size_t kMaxImportedNotes = 32768;
constexpr int kMidiStepsPerBeat = 4;

class Reader
{
public:
    explicit Reader(std::span<const std::byte> bytes) : left_(bytes) {}
    bool empty() const noexcept { return left_.empty(); }
    std::size_t size() const noexcept { return left_.size(); }
    std::uint8_t u8()
    {
        if (empty())
        {
            ok = false;
            return 0;
        }
        const auto value = std::to_integer<std::uint8_t>(left_.front());
        left_ = left_.subspan(1);
        return value;
    }
    std::uint32_t big(int count)
    {
        std::uint32_t n = 0;
        for (int i = 0; i < count; ++i)
            n = (n << 8) | u8();
        return n;
    }
    std::uint32_t vlq()
    {
        std::uint32_t n = 0;
        for (int i = 0; i < 4 && ok; ++i)
        {
            const auto b = u8();
            n = (n << 7) | (b & 0x7fu);
            if (b < 128)
                return n;
        }
        ok = false;
        return 0;
    }
    std::span<const std::byte> chunk(std::size_t bytes)
    {
        if (bytes > size())
        {
            ok = false;
            return {};
        }
        const auto part = left_.first(bytes);
        left_ = left_.subspan(bytes);
        return part;
    }
    bool ok = true;

private:
    std::span<const std::byte> left_;
};

struct Note
{
    std::uint64_t start = 0, end = 0;
    int key = 0, velocity = 0;
    int previous = -1;
};

struct Song
{
    unsigned ppqn = 0;
    std::vector<Note> notes;
};

bool readTrack(std::span<const std::byte> bytes, Song& song)
{
    Reader r(bytes);
    std::uint64_t tick = 0;
    std::array<int, base::kMidiChannels * kMidiKeys> held;
    held.fill(-1);
    std::uint8_t running = 0;
    while (r.ok && ! r.empty())
    {
        tick += r.vlq();
        if (tick > UINT32_MAX)
            return false;
        const auto first = r.u8();
        if (first == 0xff)
        {
            running = 0;
            const int type = r.u8();
            const auto n = r.vlq();
            r.chunk(n);
            if (type == 0x2f)
            {
                if (! r.ok || n != 0 || ! r.empty())
                    return false;
                break;
            }
            continue;
        }
        if (first == 0xf0 || first == 0xf7)
        {
            running = 0;
            const auto n = r.vlq();
            r.chunk(n);
            continue;
        }
        const bool status = first >= 0x80;
        if (status)
            running = first;
        if (running < 0x80 || running >= 0xf0)
            return false;
        const auto command = running & 0xf0;
        const auto key = status ? r.u8() : first;
        const auto value = command == 0xc0 || command == 0xd0 ? std::uint8_t{0} : r.u8();
        if (! r.ok || key >= kMidiKeys || value >= kMidiKeys)
            return false;
        if (command != 0x90 && command != 0x80)
            continue;
        auto& previous = held[static_cast<std::size_t>(running & (base::kMidiChannels - 1)) * kMidiKeys + key];
        if (command == 0x90 && value > 0)
        {
            if (song.notes.size() == kMaxImportedNotes)
                return false;
            song.notes.push_back({tick, tick, key, value, previous});
            previous = static_cast<int>(song.notes.size()) - 1;
        }
        else if (previous >= 0)
        {
            auto& note = song.notes[static_cast<std::size_t>(previous)];
            note.end = tick;
            previous = note.previous;
        }
    }
    for (int i : held)
        for (; i >= 0; i = song.notes[static_cast<std::size_t>(i)].previous)
            song.notes[static_cast<std::size_t>(i)].end = tick;
    return r.ok;
}

Result<Song> readSong(std::span<const std::byte> bytes)
{
    using R = Result<Song>;
    constexpr std::uint32_t kHeader = 0x4d546864, kTrack = 0x4d54726b; // MThd / MTrk
    Reader r(bytes);
    if (r.big(4) != kHeader)
        return R::failure("This file is not Standard MIDI");
    const auto headerLength = r.big(4);
    Reader h(r.chunk(headerLength));
    const auto format = h.big(2), tracks = h.big(2), ppqn = h.big(2);
    if (! h.ok || format > 1 || tracks == 0 || tracks > 256 || (format == 0 && tracks != 1) ||
        (ppqn & 0x8000u) != 0 || ppqn == 0)
        return R::failure("Unsupported MIDI file timing or track format");
    Song song;
    song.ppqn = ppqn;
    for (unsigned i = 0; i < tracks; ++i)
    {
        if (r.big(4) != kTrack)
            return R::failure("Missing MIDI track data");
        const auto length = r.big(4);
        const auto chunk = r.chunk(length);
        if (! r.ok || ! readTrack(chunk, song))
            return R::failure("Damaged or oversized MIDI track");
    }
    if (song.notes.empty())
        return R::failure("The MIDI file contains no notes");
    std::stable_sort(song.notes.begin(), song.notes.end(), [](const Note& a, const Note& b) { return a.start < b.start; });
    return song;
}

int stepFor(std::uint64_t tick, unsigned ppqn) noexcept
{
    constexpr std::uint64_t end = base::kPatterns * base::kStepsPerPattern;
    return static_cast<int>(std::min((tick * kMidiStepsPerBeat + ppqn / 2u) / ppqn, end));
}

void insertChord(model::Pattern& pattern, int track, int step, int absoluteStep, unsigned ppqn,
                 std::span<const Note> notes, bool midi, bool polyphonic, MidiImportStats& stats)
{
    std::array<const Note*, base::kMidiNotesPerStep> chosen {};
    const auto capacity = polyphonic ? chosen.size() : std::size_t{1};
    std::size_t count = 0;
    for (const auto& note : notes)
    {
        const auto existing = std::find_if(chosen.begin(), chosen.begin() + static_cast<std::ptrdiff_t>(count),
                                           [&](const Note* n) { return n->key == note.key; });
        if (existing != chosen.begin() + static_cast<std::ptrdiff_t>(count))
        {
            if ((*existing)->velocity < note.velocity)
                *existing = &note;
            continue;
        }
        if (count < capacity)
            chosen[count++] = &note;
        else
        {
            const auto weakest = std::min_element(chosen.begin(), chosen.begin() + static_cast<std::ptrdiff_t>(count),
                                                  [](const Note* a, const Note* b) { return a->velocity < b->velocity; });
            if ((*weakest)->velocity < note.velocity)
                *weakest = &note;
        }
    }
    // At most four pointers. Insertion sort keeps this small and makes the bounds visible to the toolchain.
    for (std::size_t i = 1; i < count; ++i)
    {
        const auto* note = chosen[i];
        auto at = i;
        while (at > 0 && chosen[at - 1]->key > note->key)
        {
            chosen[at] = chosen[at - 1];
            --at;
        }
        chosen[at] = note;
    }
    const auto& root = *chosen.front();
    const auto s = static_cast<std::uint8_t>(step);
    const auto t = static_cast<std::uint8_t>(track);
    const double scaled = static_cast<double>(root.start) * kMidiStepsPerBeat / static_cast<double>(ppqn);
    using model::musictime::kMaxOffset, model::musictime::kOffsetsPerStep;
    const int offset = std::clamp(static_cast<int>(std::lround((scaled - absoluteStep) * kOffsetsPerStep)), -kMaxOffset,
                                  kMaxOffset);
    pattern.cells[t][s] = {model::Trig::Full, static_cast<std::uint8_t>(root.velocity), static_cast<std::int8_t>(offset), 0};
    if (midi)
    {
        using model::LockSlot;
        constexpr LockSlot chordSlots[] {LockSlot::MidiNote, LockSlot::Note2, LockSlot::Note3, LockSlot::Note4};
        const double duration = static_cast<double>(root.end - root.start) * kMidiStepsPerBeat / static_cast<double>(ppqn);
        pattern.setLock({s, t, LockSlot::MidiLength, std::clamp(duration, 0.25, 64.0)});
        pattern.setLock({s, t, LockSlot::MidiVelocity, static_cast<double>(root.velocity)});
        pattern.setLock({s, t, chordSlots[0], static_cast<double>(root.key)});
        for (std::size_t i = 1; i < chosen.size(); ++i)
            pattern.setLock({s, t, chordSlots[i], i < count ? static_cast<double>(chosen[i]->key - root.key) : 0.0});
    }
    else
        pattern.setLock({s, t, model::LockSlot::Pitch, static_cast<double>(std::clamp(root.key - 48, -24, 24) * 100)});
    stats.notes += static_cast<int>(count);
    stats.dropped += static_cast<int>(notes.size() - count);
    ++stats.steps;
}
} // namespace

base::Result<MidiImportStats> importMidiFile(edit::CommandBus& bus, std::span<const std::byte> bytes,
                                           int scene, int pattern, int track, int maxSteps)
{
    using R = Result<MidiImportStats>;
    if (scene < 0 || scene >= base::kScenes || pattern < 0 || pattern >= base::kPatterns ||
        track < 0 || track >= base::kTracks)
        return R::failure("Select an import destination first");
    const auto& dest = bus.project().scenes[static_cast<std::size_t>(scene)];
    const auto& target = dest.tracks[static_cast<std::size_t>(track)];
    const auto type = target.type;
    const bool midi = type == model::TrackType::Midi || type == model::TrackType::As1 || type == model::TrackType::Plugin;
    const bool polyphonic = midi && ! target.usesAs1();
    if (! midi && type != model::TrackType::Sample)
        return R::failure("Select a sample, MIDI, External Synth, or plug-in track");
    auto parsed = readSong(bytes);
    if (! parsed)
        return parsed.error();
    const auto& song = parsed.value();
    auto change = std::make_unique<edit::CommandGroup>("IMPORT MIDI FILE");
    MidiImportStats stats;
    std::size_t at = 0;
    int firstStep = 0;
    for (int i = pattern; i < base::kPatterns && at < song.notes.size(); ++i)
    {
        const auto& old = dest.patterns[static_cast<std::size_t>(i)];
        const int length = model::playedSteps(old.length, maxSteps);
        auto next = std::make_unique<model::Pattern>(old);
        next->cells[static_cast<std::size_t>(track)] = {};
        std::erase_if(next->locks, [track](const auto& lock) { return lock.track == track; });
        while (at < song.notes.size())
        {
            const int step = stepFor(song.notes[at].start, song.ppqn);
            if (step >= firstStep + length)
                break;
            const auto begin = at++;
            while (at < song.notes.size() && stepFor(song.notes[at].start, song.ppqn) == step)
                ++at;
            insertChord(*next, track, step - firstStep, step, song.ppqn,
                        std::span<const Note>(song.notes).subspan(begin, at - begin), midi, polyphonic, stats);
        }
        if (*next != old)
            change->add(edit::makeExchange("IMPORT MIDI FILE", edit::patternSlot(base::SceneIndex{scene}, base::PatternIndex{i}),
                                          std::move(next)));
        ++stats.patterns;
        firstStep += length;
    }
    stats.dropped += static_cast<int>(song.notes.size() - at);
    if (stats.steps == 0)
        return R::failure("The MIDI notes start after the available patterns");
    if (! change->empty())
        bus.execute(std::move(change));
    return stats;
}
} // namespace domain
