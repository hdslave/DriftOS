#include "domain/Slink.h"
#include "model/MusicTime.h"
#include "model/Pattern.h"
#include "model/Track.h"
#include "model/TrackLoop.h"

#include <algorithm>
#include <charconv>
#include <cmath>

namespace domain::slink
{
int midiPitch(std::string_view name) noexcept
{
    constexpr std::string_view keys = "C D EF G A B";
    if (name.empty() || name.front() == ' ')
        return -1;
    const auto key = keys.find(name.front());
    if (key == keys.npos)
        return -1;
    name.remove_prefix(1);
    const bool sharp = name.starts_with('#');
    if (sharp)
        name.remove_prefix(1);
    int octave = 0;
    const auto end = name.data() + name.size();
    const auto result = std::from_chars(name.data(), end, octave);
    if (result.ec != std::errc {} || result.ptr != end || octave < -1 || octave > 9)
        return -1;
    const int pitch = (octave + 1) * 12 + static_cast<int>(key) + sharp;
    return pitch <= 127 ? pitch : -1;
}

Report print(model::Pattern& p, const model::Track& tr, int track, int length, int projectSwing, const Score& score,
             Options opt)
{
    using namespace model::musictime;
    using Slot = model::LockSlot;
    constexpr double periods[] = {8, 4, 8.0 / 3, 2, 4.0 / 3, 1, 2.0 / 3, 0.5, 1.0 / 3, 0.25};
    if (track < 0 || track >= base::kTracks || score.count < 1 || score.count > 32 ||
        score.division < 0 || score.division >= 10)
        return {"INVALID SLINK SCORE"};
    const auto t = static_cast<std::size_t>(track);
    const auto grid = model::trackloop::gridOf(length, p.loops.start[t], p.loops.length[t], p.loops.rate[t], p.loops.reset);
    const double unit = grid.step / kQuartersPerStep;
    const double span = grid.length * unit;
    const double period = periods[score.division];
    const double swing = opt.swing ? 2 * score.swing - 1 : 0;
    const double delay = grid.swings ? unit * projectSwing / kSwingPerStep : 0;
    const auto at = [&](int k) { return (k + (k % 2 ? swing : 0)) * period; };
    Report r {};
    r.truncated = score.count * period > span + 1e-6;
    auto& cells = p.cells[t];
    constexpr auto& pitches = model::kNoteSlots;
    const auto clear = [&](int s)
    {
        // The private Slink build uses the plug-in track's otherwise unused MIDI CC2
        // controls as a marked pair for the slide start. Keep unrelated controller locks.
        const auto* tag = p.lock(s, track, Slot::Cc2P4);
        if (tag && tag->value == 83 && p.lock(s, track, Slot::Cc2P5) && p.lock(s, track, Slot::Cc2P6) &&
            p.lock(s, track, Slot::PitchBend))
            for (auto slot : {Slot::Cc2P4, Slot::Cc2P5, Slot::Cc2P6, Slot::PitchBend})
                p.clearLock(s, track, slot);
        for (auto slot : pitches)
            p.clearLock(s, track, slot);
        p.clearLock(s, track, Slot::MidiLength);
        p.clearLock(s, track, Slot::MidiVelocity);
    };
    if (! opt.merge && (tr.seq.gen.enabled || std::ranges::any_of(tr.midiFx, [](const auto& fx)
        { return fx.type != 0 && ! fx.bypass; })))
    {
        p.midiFxOff[t] = true;
        p.printedGenerator[t] = tr.seq.gen.enabled;
    }
    if (! opt.merge)
        for (int i = 0; i < grid.length; ++i)
        {
            const int s = grid.start + i;
            auto& cell = cells[static_cast<std::size_t>(s)];
            if (cell.trig == model::Trig::Full || cell.trig == model::Trig::Half)
            {
                ++r.replaced;
                cell = {};
            }
            clear(s);
        }

    int previous = 0, last = -1;
    for (int k = 0; at(k) < span - 1e-7 && (! opt.once || k < score.count); ++k)
    {
        const double time = at(k);
        if (score.resetBars && std::floor(time / (16 * score.resetBars)) != std::floor(at(k - 1) / (16 * score.resetBars)))
            previous = 0;
        // TB-3PO resets to index zero and advances BEFORE sounding the first clock.
        const int index = (previous + 1) % score.count;
        const auto& step = score.steps[static_cast<std::size_t>(index)];
        const auto& from = score.steps[static_cast<std::size_t>(previous)];
        const bool open = step.gate || from.slide;
        previous = index;
        if (! open)
            continue;
        // Prefer the nearest nominal cell. Compensate for the host's delayed odd steps.
        int i = std::clamp(static_cast<int>(std::lround(time / unit)), last + 1, grid.length);
        const auto offset = [&](int n) { return (time - n * unit - (n % 2 ? delay : 0)) * kOffsetsPerStep; };
        if (i > last + 1 && (i == grid.length || offset(i) < -kMaxOffset))
            --i;
        if (i == grid.length || std::abs(std::lround(offset(i))) > kMaxOffset)
            return {"NOTES TOO CLOSE - USE A FASTER TRACK RATE"};
        last = i;
        const int s = grid.start + i;
        auto& cell = cells[static_cast<std::size_t>(s)];
        if (opt.merge && ! cell.empty())
        {
            ++r.skipped;
            continue;
        }
        const auto* transpose = p.lock(s, track, Slot::Pitch);
        const int pitch = step.pitch - tr.seq.transpose - (transpose ? static_cast<int>(std::lround(transpose->value)) : 0);
        if (pitch < 0 || pitch > 119)
            return {"PITCH OUT OF PIANO ROLL RANGE"};
        clear(s);
        if (const auto* v = p.lock(s, track, Slot::Velocity); v && v->value == 0)
            p.clearLock(s, track, Slot::Velocity);
        const int off = static_cast<int>(std::lround(offset(i)));
        const double duration = at(k + 1) - time;
        const bool slide = opt.slides && step.slide && (! opt.once || k + 1 < score.count ||
                                                       std::abs(at(k + 1) - span) < 1e-6);
        // Leave an overlap across rounded onsets, including ties across the loop boundary.
        const double gate = slide ? duration + 3.0 / 120 : duration * score.gate;
        r.rounded |= gate < 0.25 || std::abs(off - offset(i)) > 1e-5;
        r.appletSlide |= slide && score.applet && ! score.precise;
        cell = {model::Trig::Full, static_cast<std::uint8_t>(opt.accents && step.accent ? 127 : 80),
                static_cast<std::int8_t>(off), 0};
        const auto lock = [&](Slot slot, double value)
        {
            p.setLock({static_cast<std::uint8_t>(s), static_cast<std::uint8_t>(track), slot, value});
        };
        if (score.precise)
        {
            for (auto slot : {Slot::Cc2P4, Slot::Cc2P5, Slot::Cc2P6, Slot::PitchBend})
                if (p.lock(s, track, slot))
                    return {"EXISTING MIDI CONTROLLER LOCKS"};
            const int origin = opt.slides && from.slide ? from.pitch * 128 + from.fine + 1 : 0;
            if (origin < 0 || origin > 16383)
                return {"SLIDE OUT OF RANGE"};
            lock(Slot::Cc2P4, 83);
            lock(Slot::Cc2P5, origin >> 7);
            lock(Slot::Cc2P6, origin & 127);
            lock(Slot::PitchBend, step.fine * 32);
        }
        lock(Slot::MidiNote, pitch);
        lock(Slot::MidiLength, std::max(0.25, gate));
        for (std::size_t j = 1; j < pitches.size(); ++j)
            if (tr.midi.notes[j])
                lock(pitches[j], 0);
        if (tr.seq.offset || p.lock(s, track, Slot::Offset))
            lock(Slot::Offset, off);
        if (tr.seq.retriggerCount > 1 || p.lock(s, track, Slot::RetriggerCount))
            lock(Slot::RetriggerCount, 1);
        if (tr.seq.probability != 100 || p.lock(s, track, Slot::Probability))
            lock(Slot::Probability, 100);
        if (tr.seq.condition || p.lock(s, track, Slot::Condition))
            lock(Slot::Condition, 0);
        ++r.written;
    }
    if (! r.written)
        r.error = r.skipped ? "NO FREE STEPS" : "NO NOTES IN RANGE";
    return r;
}
}
