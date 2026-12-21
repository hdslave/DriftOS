// One draft per track. Only explicit writes and assignments change the document.
#include "app/views/track/TrackShared.h"

#include "app/Document.h"
#include "app/EngineHost.h"
#include "domain/Chords.h"
#include "domain/NoteSteps.h"
#include "edit/CommandBus.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/screens/miditrack/ChordView.h"
#include "model/Project.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>

namespace app::track
{
namespace
{
namespace ch = domain::chords;
using Action = gui::screens::ChordAction;
using Slot = model::LockSlot;
constexpr std::array advances{0, 1, 2, 4, 8};

struct Draft
{
    ch::Shape played;
    ch::Controls knobs;
    int mode = 0, step = 0, octave = 4, bank = 0, selected = -1, advance = 1;
    int velocity = 100, quarters = 4, mono = 0;
    bool padLock = false, overlay = false, more = false, transposeKeys = false, numbers = false;
    model::TrackType type = model::TrackType::Thru;
};

std::string signedText(int value)
{
    return (value > 0 ? "+" : "") + std::to_string(value);
}
std::string number(int n)
{
    return (n < 10 ? "0" : "") + std::to_string(n);
}
std::string pitches(const ch::Keys& keys, bool raw)
{
    std::string text;
    for (int k : keys)
    {
        if (! text.empty())
            text += " ";
        text += raw ? std::to_string(k) : ch::pitch(k);
    }
    return text;
}
std::string lower(std::string_view s)
{
    std::string result(s);
    for (char& c : result)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    return result;
}

std::string readBank(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto length = file.tellg();
    if (length <= 0 || length > 1024 * 1024)
        return {};
    std::string data(static_cast<std::size_t>(length), '\0');
    file.seekg(0);
    if (! file.read(data.data(), length))
        return {};
    return data;
}

struct Editor
{
    explicit Editor(Shared& state) : sh(state)
    {
        if (sh.ctx.document)
        {
            const auto& document = *sh.ctx.document;
            const auto folder = document.dataDir() / "Chords";
            auto midi = readBank(folder / "MIDI.tsv");
            if (midi.empty() && ! document.bootUsbRoot().empty())
                midi = readBank(document.bootUsbRoot() / "driftos-data/driftos/Chords/MIDI.tsv");
            banks = ch::library(readBank(folder / "User.tsv"), midi);
        }
        else
            banks = ch::library({});
    }

    Shared& sh;
    std::vector<ch::Bank> banks;
    std::array<ch::Shape, 8> kept{};
    std::array<int, 8> keptStrum{};
    ch::Shape clipboard;
    int copiedStrum = 0;
    std::array<std::array<Draft, base::kTracks>, base::kScenes> drafts{};
    gui::screens::ChordView view;
    domain::TrackPattern at{-1, -1, -1};
    std::uint64_t generation = 0;
    int replaceKeep = -1, undoStep = -1;
    std::uint64_t undoRevision = 0;
    bool pendingKeep = false, needsUpdate = true, auditioning = false;
    // Only the control that started the current preview may end it.
    static constexpr int timed = -2, touch = -1;
    int held = timed, heldSource = 0;
    bool stopPending = false;
    std::vector<int> undoSteps;
    std::uint64_t revision = 0;
    ch::Result result;

    Draft& draft() { return drafts[at.scene][at.track]; }
    const model::Track& track() const { return sh.project().scenes[at.scene].tracks[at.track]; }
    const model::Pattern& pattern() const { return sh.project().scenes[at.scene].patterns[at.pattern]; }
    int length() const { return sh.playedSteps(pattern().length); }
    bool mono() const { return track().usesAs1(); }
    bool same() const
    {
        return sh.bus().generation() == generation && at.track == sh.track() && at.scene == sh.scene() &&
               at.pattern == sh.pattern();
    }
    std::uint64_t currentRevision() const
    {
        const auto& r = sh.bus().sceneRevisions()[at.scene];
        return std::max(r.scene, r.pattern(at.pattern));
    }
    int locked(int step, Slot slot, int fallback) const
    {
        if (step >= 0)
            if (const auto* lock = pattern().lock(step, at.track, slot))
                return static_cast<int>(std::lround(lock->value));
        return fallback;
    }
    ch::Shape read(int step) const
    {
        ch::Shape s;
        const auto& midi = track().midi;
        if (track().type == model::TrackType::Sample && ! midi.sampleChord &&
            (step < 0 || ! pattern().lock(step, at.track, Slot::Strum)))
            return {{60}, -1, {}};
        const int baseKey = locked(step, Slot::MidiNote, midi.notes[0]);
        for (std::size_t i = 0; i < model::kNoteSlots.size(); ++i)
        {
            const int offset = i ? locked(step, model::kNoteSlots[i], midi.notes[i]) : 0;
            const int k = baseKey + offset;
            if ((i && ! offset) || k < 0 || k > 127 || std::find(s.keys.begin(), s.keys.end(), k) != s.keys.end())
                continue;
            s.keys.push_back(k);
        }
        std::sort(s.keys.begin(), s.keys.end());
        return s;
    }
    bool occupied(int step) const
    {
        const auto kind = pattern().cells[at.track][step].trig;
        return kind == model::Trig::Full || kind == model::Trig::Half;
    }
    void load(ch::Shape shape, int ticks, bool selectMode = true)
    {
        auto& d = draft();
        d.played = std::move(shape);
        d.knobs = {};
        d.knobs.strum = std::clamp(ticks, -model::kMaxStrum, model::kMaxStrum);
        if (selectMode)
            d.mode = d.played.keys.size() > 1 ? 1 : 0;
        d.selected = -1;
        d.transposeKeys = false;
        if (! d.played.keys.empty())
            d.octave = std::clamp(d.played.keys.front() / 12, 0, 9);
    }
    void recall(int step)
    {
        auto& d = draft();
        load(read(step), locked(step, Slot::Strum, track().midi.strum), step < 0 || view.autoBuild);
        if (mono() && d.played.keys.size() > 1 && d.knobs.strum)
            d.mono = 2;
        d.velocity = track().midi.velocity > 0 ? std::clamp(track().midi.velocity, 1, 127) : 100;
        d.quarters = std::clamp(static_cast<int>(std::lround(track().midi.length * 4)), 1, 256);
        if (step >= 0)
        {
            d.velocity = pattern().cells[at.track][step].velocity;
            if (track().type == model::TrackType::Midi || track().type == model::TrackType::As1)
                d.velocity =
                    locked(step, Slot::MidiVelocity, track().midi.velocity > 0 ? track().midi.velocity : d.velocity);
            d.velocity = std::clamp(d.velocity, 1, 127);
            d.quarters = std::clamp(domain::stepNoteLengthTicks(pattern(), track().midi, at.track, step) / 30, 1, 256);
        }
    }
    // The surface asks on every input and frame, including when the editor has never opened.
    const bool* padLock() const
    {
        const int scene = sh.scene(), trackIndex = sh.track();
        const auto& d = drafts[scene][trackIndex];
        if (! d.padLock || sh.bus().generation() != generation)
            return nullptr;
        const auto& t = sh.project().scenes[scene].tracks[trackIndex];
        return t.type == d.type && ! t.isFrozen() ? &d.padLock : nullptr;
    }
    void stop()
    {
        held = timed;
        stopPending = auditioning && sh.ctx.engine && ! sh.ctx.engine->bridge().post(engine::notes::Preview{});
        auditioning = stopPending; // retry a full bridge on the next UI frame
    }
    void release(int owner)
    {
        if (held == timed || held != owner)
            return;
        if (owner == touch && sh.ctx.engine)
        {
            engine::notes::Preview lift;
            lift.gate = engine::notes::Preview::Gate::Lift;
            if (sh.ctx.engine->bridge().post(lift))
            {
                held = timed;
                return;
            }
        }
        stop();
    }
    void sync()
    {
        if (! same())
        {
            if (at.track >= 0)
                stop();
            if (generation != sh.bus().generation())
            {
                drafts = {};
                generation = sh.bus().generation();
            }
            at = {sh.scene(), sh.pattern(), sh.track()};
            undoSteps.clear();
            undoStep = replaceKeep = -1;
            pendingKeep = false;
            needsUpdate = true;
        }
        auto& d = draft();
        if (d.type != track().type || d.played.keys.empty())
        {
            d = {};
            d.type = track().type;
            recall(-1);
            if (const auto* state = sh.ctx.state())
                d.step = state->bars.shown() * base::kStepsPerBar;
            needsUpdate = true;
        }
        d.step = std::clamp(d.step, 0, length() - 1);
        needsUpdate |= revision != currentRevision();
    }
    bool overlay() { return draft().overlay || banks[draft().bank].pads.size() == 8; }
    const ch::Shape& pad(int index)
    {
        return index >= 8 && overlay() ? kept[index - 8] : banks[draft().bank].pads[index];
    }
    ch::Shape destination(ch::Shape shape)
    {
        if (mono() && ! shape.keys.empty() && draft().mono != 2)
        {
            const int root = ch::rootOf(shape);
            const auto it =
                std::find_if(shape.keys.begin(), shape.keys.end(), [root](int k) { return k % 12 == root; });
            return {{draft().mono == 0 && it != shape.keys.end() ? *it : shape.keys.front()}, -1, {}};
        }
        return shape;
    }
    int strum() { return mono() && draft().mono == 2 && ! draft().knobs.strum ? 24 : draft().knobs.strum; }
    std::string blocked(const ch::Keys& keys) const
    {
        if (track().type == model::TrackType::Thru || track().isFrozen())
            return "Select a playable track";
        if (keys.empty())
            return "Select notes";
        if (track().type == model::TrackType::Sample)
        {
            if (track().playback.stretch != model::StretchMode::Off)
                return "Set TIME STRETCH to OFF";
            if ((keys.front() - 60) * 100 + track().playback.pitchCents < -2400 ||
                (keys.back() - 60) * 100 + track().playback.pitchCents > 2400)
                return "Sample range is +/-24 st";
        }
        return {};
    }
    void hear(bool original, int owner = timed, int source = 0)
    {
        if (! original && ! result.error.empty())
            return;
        const auto keys = destination(original ? draft().played : result.shape).keys;
        const auto error = blocked(keys);
        if (! error.empty())
            return sh.toast(error);
        if (! sh.ctx.engine)
            return;
        engine::notes::Preview p;
        p.scene = static_cast<std::uint8_t>(at.scene);
        p.track = static_cast<std::uint8_t>(at.track);
        p.type = track().type;
        p.count = static_cast<std::uint8_t>(keys.size());
        p.velocity = static_cast<std::uint8_t>(draft().velocity);
        p.length = static_cast<float>(draft().quarters) * 0.25f;
        p.strum = static_cast<std::int8_t>(original && ! mono() ? 0 : strum());
        if (owner != timed && p.type == model::TrackType::Plugin)
            p.gate = engine::notes::Preview::Gate::Hold;
        std::copy(keys.begin(), keys.end(), p.pitches.begin());
        if (! sh.ctx.engine->bridge().post(p))
            sh.toast("Preview busy");
        else
        {
            held = p.gate == engine::notes::Preview::Gate::Hold ? owner : timed;
            heldSource = source;
            stopPending = false;
            auditioning = true;
        }
    }
    void selectBank(int index)
    {
        stop();
        draft().bank = index;
        draft().selected = -1;
        draft().overlay = false;
        pendingKeep = false;
        needsUpdate = true;
    }
    void browse()
    {
        if (! sh.ctx.host)
            return;
        gui::ListRequest list{};
        list.title = "CHORD SET";
        list.current = draft().bank;
        list.grouped = true;
        list.touchScroll = true;
        list.items.reserve(banks.size());
        for (const auto& bank : banks)
            list.items.push_back({.label = bank.title, .group = bank.category});
        list.search = [this](std::string_view text, std::vector<int>& hits)
        {
            const auto q = lower(text);
            hits.clear();
            for (std::size_t i = 0; i < banks.size(); ++i)
            {
                const auto& b = banks[i];
                if (lower(b.title + " " + b.category).find(q) != std::string::npos ||
                    std::any_of(b.pads.begin(), b.pads.end(),
                                [&](const auto& s) { return lower(ch::symbol(s)).find(q) != std::string::npos; }))
                    hits.push_back(static_cast<int>(i));
            }
        };
        list.onChoose = [this](int i, const gui::ListItem&)
        {
            if (! same() || i < 0 || i >= static_cast<int>(banks.size()))
                return;
            selectBank(i);
        };
        sh.ctx.host->showList(std::move(list));
    }
    void turn(int column, int by, bool voicing)
    {
        auto& d = draft();
        auto& k = d.knobs;
        const auto adjust = [by](int& v, int lo, int hi) { v = std::clamp(v + by, lo, hi); };
        if (voicing)
        {
            switch (column)
            {
            case 0:
                adjust(k.transpose, -24, 24);
                break;
            case 1:
                adjust(k.extend, 0, static_cast<int>(ch::extensions.size()) - 1);
                break;
            case 2:
                adjust(k.invert, -7, 7);
                break;
            case 3:
                adjust(k.spread, 0, 3);
                break;
            case 4:
                k.voices = std::clamp((k.voices ? k.voices - 1 : 0) + by, 0, 7);
                if (k.voices)
                    ++k.voices;
                break;
            case 5:
                adjust(k.strum, -model::kMaxStrum, model::kMaxStrum);
                break;
            }
            return;
        }
        switch (column)
        {
        case 0:
            adjust(d.octave, 0, 9);
            break;
        case 1:
            adjust(d.velocity, 1, 127);
            break;
        case 2:
            adjust(d.quarters, 1, 256);
            break;
        case 3:
            adjust(d.played.root, -1, 11);
            d.played.name.clear();
            break;
        case 4:
            if (mono())
                adjust(d.mono, 0, 2);
            else
                d.numbers = by > 0;
            break;
        case 5:
            adjust(d.advance, 0, static_cast<int>(advances.size()) - 1);
            break;
        }
    }
    void refresh()
    {
        auto& d = draft();
        auto& k = d.knobs;
        result = ch::build(d.played, k);
        const auto out = destination(result.shape);
        auto& v = view;
        v.mode = d.mode;
        v.more = d.more;
        v.step = d.step;
        v.octave = d.octave;
        v.length = length();
        v.bar = d.step / base::kStepsPerBar;
        v.bank = pendingKeep ? "Choose slot 9-16" : "Set   " + banks[d.bank].title;
        v.kept = overlay();
        v.selectedPad = d.selected;
        v.mono = mono();
        v.numbers = d.numbers;
        v.transposeKeys = d.transposeKeys;
        v.root = d.played.root < 0 ? "Auto" : ch::pitch(d.played.root).substr(0, ch::pitch(d.played.root).size() - 1);
        v.policy = std::array{"Root", "Bass", "Arp"}[d.mono];
        v.input.fill(false);
        v.output.fill(false);
        for (int n : d.played.keys)
            v.input[n] = true;
        for (int n : out.keys)
            v.output[n] = true;
        v.played = "Played   " + ch::symbol(d.played);
        v.sourceNotes = pitches(d.played.keys, d.numbers);
        const auto error = result.error.empty() ? blocked(out.keys) : result.error;
        v.result = (mono() ? v.policy : "Result") + "   " + ch::symbol(out);
        v.resultNotes = error.empty() ? pitches(out.keys, d.numbers) : error;
        v.canWrite = error.empty();
        for (int i = 0; i < base::kPads; ++i)
        {
            v.pads[i] = pad(i).keys.empty() ? "-" : ch::symbol(pad(i));
            const int step = v.bar * base::kStepsPerBar + i;
            v.steps[i] = step < v.length && occupied(step) ? ch::symbol(read(step)) : "";
        }
        v.write = (v.occupied() ? "Replace " : "Write ") + ch::symbol(out) + "   /   Step " + number(d.step + 1);
        v.padLock = d.padLock;
        const int ticks = strum();
        v.menuValues = {d.padLock ? "ON" : "OFF", banks[d.bank].title, signedText(k.transpose) + " st",
                        signedText(k.invert), k.voices ? std::to_string(k.voices) : "Auto",
                        ticks ? signedText(ticks * model::kStrumStepMs) + " ms" : "Off"};
        if (d.mode && ! d.more)
        {
            v.labels = {"Transpose", "Extend", "Invert", "Spread", "Voices", "Strum"};
            v.values = {v.menuValues[2], ch::extensions[k.extend], v.menuValues[3], ch::spreads[k.spread],
                        v.menuValues[4], v.menuValues[5]};
        }
        else
        {
            v.labels = {"Octave", "Strike", "Length", "Root", mono() ? "Mono" : "Display", "Advance"};
            v.values = {std::to_string(d.octave),
                        std::to_string(d.velocity),
                        std::to_string(d.quarters / 4) + std::array{".00", ".25", ".50", ".75"}[d.quarters % 4],
                        v.root,
                        mono()      ? v.policy
                        : d.numbers ? "MIDI"
                                    : "Names",
                        d.advance ? signedText(advances[d.advance]) : "Off"};
        }
        revision = currentRevision();
        needsUpdate = false;
    }

    const void* fill()
    {
        sync();
        if (needsUpdate)
            refresh();
        view.activeStep = sh.playStep(length()) - 1;
        return &view;
    }

    bool padEvent(int index, int source, int velocity)
    {
        if (velocity == 0)
        {
            if (heldSource == source)
                release(index);
            return true;
        }
        sync();
        return act(Action::Pad, index, velocity, source);
    }
    bool act(Action a, int n, int by, int source = 0)
    {
        if (a == Action::Release)
        {
            release(n);
            return true;
        }
        if (a == Action::Close)
        {
            stop();
            return true;
        }
        if (! same())
        {
            sync();
            sh.toast("Track changed - select again");
            return true;
        }
        if ((a == Action::Write || a == Action::Default || a == Action::Clear) && revision != currentRevision())
        {
            needsUpdate = true;
            sh.toast("Pattern changed - review step");
            return true;
        }
        // A locked panel pad can play while another screen owns the display. Defer building the
        // 16 pad labels and step previews until a screen actually asks for the editor view.
        const bool offscreenPad = a == Action::Pad && by > 0 && sh.ctx.host &&
                                  sh.ctx.host->current().id != "track.chords";
        if (offscreenPad)
            pendingKeep = false;
        else
            fill();
        auto& d = draft();
        auto& keys = d.played.keys;
        bool audition = false;
        int owner = timed;
        if (held != timed && (a == Action::Mode || a == Action::More || a == Action::Bank))
            stop();
        if (a != Action::Pad && a != Action::Keep)
            pendingKeep = false;
        switch (a)
        {
        case Action::Mode:
            d.mode = std::clamp(n, 0, 2);
            d.more = false;
            d.transposeKeys = false;
            if (! d.mode)
                load({{keys.empty() ? 60 : keys.front()}, -1, {}}, 0);
            break;
        case Action::Key:
            if (n < 0 || n > 127)
                return false;
            if (d.transposeKeys)
            {
                const int root = ch::rootOf(d.played);
                const int pitch = keys.front() + (root - keys.front() % 12 + 12) % 12;
                if (std::abs(n - pitch) > 24)
                    return sh.toast("Transpose range +/-24"), true;
                d.knobs.transpose = n - pitch;
            }
            else
            {
                if (! d.mode)
                    keys = {n};
                else if (auto pos = std::find(keys.begin(), keys.end(), n); pos != keys.end())
                {
                    if (keys.size() == 1)
                        return sh.toast("Keep one note"), true;
                    keys.erase(pos);
                }
                else if (keys.size() < base::kMidiNotesPerStep)
                    keys.insert(std::lower_bound(keys.begin(), keys.end(), n), n);
                else
                    return sh.toast("Eight notes selected"), true;
                d.played.name.clear();
                d.selected = -1;
            }
            audition = true;
            owner = touch;
            break;
        case Action::Pad:
            if (n < 0 || n >= base::kPads)
                return false;
            if (by > 0)
                d.velocity = std::clamp(by, 1, 127);
            if (pendingKeep && n >= 8)
            {
                if (! kept[n - 8].keys.empty() && replaceKeep != n)
                {
                    replaceKeep = n;
                    return sh.toast("Tap again to replace kept chord"), true;
                }
                kept[n - 8] = result.shape;
                keptStrum[n - 8] = d.knobs.strum;
                pendingKeep = false;
                replaceKeep = -1;
                sh.toast("Chord kept");
            }
            else
            {
                if (pad(n).keys.empty())
                    return sh.toast("Choose KEEP first"), true;
                // Kept pitches already include the knobs in effect when the pad was saved.
                if (n >= 8 && overlay())
                {
                    d.knobs = {};
                    d.knobs.strum = keptStrum[n - 8];
                }
                d.played = pad(n);
                d.selected = n;
                owner = by > 0 ? n : touch;
                d.octave = std::clamp(keys.front() / 12, 0, 9);
                audition = true;
            }
            break;
        case Action::Octave:
            d.octave = std::clamp(d.octave + n, 0, 9);
            break;
        case Action::Played:
            hear(true, touch);
            return true;
        case Action::Result:
            hear(false, touch);
            return true;
        case Action::Reset:
            d.knobs = {};
            d.transposeKeys = false;
            break;
        case Action::MenuTurn:
            if (n == 0)
            {
                d.padLock = by == 0 ? ! d.padLock : by > 0;
                if (! d.padLock)
                    stop();
            }
            else if (n == 1)
                selectBank(std::clamp(d.bank + by, 0, static_cast<int>(banks.size()) - 1));
            else if (n >= 2 && n < base::kKnobs)
            {
                constexpr std::array knobs{0, 2, 4, 5};
                turn(knobs[n - 2], std::clamp(by, -128, 128), true);
                audition = held >= 0;
                owner = held;
            }
            break;
        case Action::Turn:
            turn(n, std::clamp(by, -128, 128), d.mode && ! d.more);
            audition = d.mode && ! d.more;
            owner = held;
            break;
        case Action::Bar:
            n = std::clamp(view.bar + n, 0, (length() - 1) / base::kStepsPerBar) * base::kStepsPerBar;
            [[fallthrough]];
        case Action::Step:
            if (n < 0 || n >= length())
                return false;
            d.step = n;
            if (occupied(n))
            {
                recall(n);
                audition = true;
            }
            break;
        case Action::Write:
        case Action::Default:
        {
            if (! view.canWrite)
                return sh.toast(view.resultNotes), true;
            const auto out = destination(result.shape);
            if (a == Action::Default && out.keys.front() > 119)
                return sh.toast("Track default must start at B9 or lower"), true;
            const auto before = currentRevision();
            const bool ok = a == Action::Write
                                ? ch::write(sh.bus(), at, d.step, out.keys, strum(), d.velocity, d.quarters * 0.25)
                                : ch::assign(sh.bus(), at, out.keys, strum());
            if (! ok)
                return sh.toast("Cannot apply this voicing"), true;
            if (before != currentRevision())
            {
                if (before != undoRevision)
                    undoSteps.clear();
                undoStep = a == Action::Write ? d.step : -2;
                undoSteps.push_back(undoStep);
                if (undoSteps.size() > 4)
                    undoSteps.erase(undoSteps.begin());
                undoRevision = currentRevision();
            }
            if (a == Action::Write)
            {
                sh.toast(ch::symbol(out) + "   Step " + number(d.step + 1));
                const int start = view.bar * base::kStepsPerBar;
                d.step =
                    start + (d.step - start + advances[d.advance]) % std::min(base::kStepsPerBar, length() - start);
            }
            else
                sh.toast("Track default set");
            break;
        }
        case Action::Undo:
            if (undoStep == -1 || undoRevision != currentRevision() ||
                (sh.bus().undoLabel() != (undoStep == -2 ? "TRACK CHORD" : "WRITE CHORD") &&
                 sh.bus().undoLabel() != "CLEAR TRIGGERS") ||
                ! sh.bus().undo())
                return sh.toast("No chord edit to undo here"), true;
            if (undoStep >= 0)
                d.step = undoStep;
            if (undoStep == -2 || occupied(d.step))
                recall(undoStep == -2 ? -1 : d.step);
            undoSteps.pop_back();
            undoStep = undoSteps.empty() ? -1 : undoSteps.back();
            undoRevision = currentRevision();
            break;
        case Action::More:
            d.more = ! d.more;
            break;
        case Action::AutoBuild:
            view.autoBuild = ! view.autoBuild;
            break;
        case Action::Bank:
            browse();
            return true;
        case Action::Keep:
            if (result.shape.keys.empty())
                return sh.toast("Select a valid chord"), true;
            d.overlay = true;
            pendingKeep = true;
            replaceKeep = -1;
            break;
        case Action::Overlay:
            d.overlay = ! d.overlay;
            break;
        case Action::Copy:
            if (! result.shape.keys.empty())
            {
                clipboard = result.shape;
                copiedStrum = d.knobs.strum;
                sh.toast("Notes copied");
            }
            break;
        case Action::Paste:
            if (clipboard.keys.empty())
                return sh.toast("Copy notes first"), true;
            load(clipboard, copiedStrum);
            d.more = false;
            audition = true;
            break;
        case Action::Clear:
            if (! track().isFrozen() && track().type != model::TrackType::Thru && occupied(d.step) &&
                domain::clearTriggers(sh.bus(), at, base::stepBit(d.step)))
            {
                undoSteps.clear();
                undoStep = d.step;
                undoSteps.push_back(d.step);
                undoRevision = currentRevision();
            }
            break;
        case Action::Root:
            d.played.root = -1;
            d.played.name.clear();
            break;
        case Action::Mono:
            d.mono = (d.mono + 1) % 3;
            break;
        case Action::Numbers:
            d.numbers = ! d.numbers;
            break;
        case Action::TransposeKeys:
            d.transposeKeys = ! d.transposeKeys;
            d.mode = 1;
            d.more = false;
            break;
        case Action::Play:
            if (sh.ctx.engine)
                sh.ctx.engine->bridge().transport(view.activeStep >= 0 ? engine::TransportCmd::Stop
                                                                       : engine::TransportCmd::Play);
            break;
        case Action::Release:
        case Action::Close:
            break;
        }
        if (offscreenPad)
        {
            result = ch::build(d.played, d.knobs);
            needsUpdate = true;
        }
        else
            refresh();
        if (audition)
            hear(false, owner, a == Action::Pad ? source : heldSource);
        return true;
    }
};
} // namespace

void registerChords(UiRouter& router, Shared& sh)
{
    auto part = std::make_shared<Editor>(sh);
    router.addFrame(
        [part](double)
        {
            auto* host = part->sh.ctx.host;
            if (! part->auditioning || ! host)
                return;
            const bool left = host->current().id != "track.chords" && (part->held == Editor::touch || ! part->padLock());
            if (part->stopPending || left || ! part->same() || host->popupOpen() ||
                host->state().padMuteView != gui::UiState::PadMuteView::None)
                part->stop();
        });
    router.addView("chords.locked", [part] { return part->padLock(); });
    router.addCommand("chords.pad", [part](const gui::UiCommand& c) { return part->padEvent(c.a, c.b, c.c); });
    router.addView("chords", [part] { return part->fill(); });
    router.addCommand("chords.edit",
                      [part](const gui::UiCommand& c) { return part->act(static_cast<Action>(c.a), c.b, c.c); });
}
} // namespace app::track
