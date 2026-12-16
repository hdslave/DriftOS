// UNIVERSAL PROJECT LOADING: OpenAdapter, openBundle's ChunkAdapter (Universal.h). Which app wrote each chunk without
// this app's writer mark:
//
//   1. the folder the bundle was in (the caller's hint: the import's), for every such chunk;
//   2. else each chunk's own content (Detect.cpp): it is theirs only when it shows a shape only freesp16 / LiveSP16
//      write and this app has dropped on every save since v0.0.3. Every other unmarked chunk may be one this app saved
//      last, so it is read as this app's, as before this facility. Which app of the pair the converted chunks are
//      follows from every unmarked chunk's shapes. v0.0.1 and v0.0.2 kept such shapes through their own saves, so this
//      is no proof for a bundle they saved: the app opens its own folders with no adapter (README.md).
#include "services/universal/Sources.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>

namespace services::universal
{
namespace
{
constexpr std::size_t kChunks = 1 + base::kScenes;
constexpr std::size_t slotOf(int chunk) noexcept { return static_cast<std::size_t>(chunk + 1); }

App familyApp(const Trace& t) noexcept
{
    if (t.freesp16 && ! t.liveSp16)
        return App::Freesp16;
    if (t.liveSp16 && ! t.freesp16)
        return App::LiveSp16;
    return App::Freesp16Family;
}
bool isFamily(App a) noexcept { return a == App::Freesp16 || a == App::LiveSp16 || a == App::Freesp16Family; }
} // namespace

struct OpenAdapter::State
{
    std::optional<App> hint;
    struct Chunk
    {
        bool marked = false, foreign = false;
        Trace trace;
        App source = App::DriftOs;
        Report report; // this chunk's notes (chunks convert on several threads; merged in chunk order)
    };
    std::array<Chunk, kChunks> chunks {};
};

OpenAdapter::OpenAdapter(std::optional<App> hint) : state_(std::make_unique<State>()) { state_->hint = hint; }
OpenAdapter::~OpenAdapter() = default;

void OpenAdapter::marked(int chunk)
{
    if (slotOf(chunk) < kChunks)
        state_->chunks[slotOf(chunk)].marked = true;
}

void OpenAdapter::observe(int chunk, const store::cbor::Value& value)
{
    if (slotOf(chunk) >= kChunks)
        return;
    auto& c = state_->chunks[slotOf(chunk)];
    c.foreign = true;
    c.trace = traceOf(chunk, value);
}

void OpenAdapter::decide()
{
    auto& chunks = state_->chunks;
    Trace all; // what the foreign chunks show together
    for (const auto& c : chunks)
        if (c.foreign)
        {
            all.freesp16 |= c.trace.freesp16 || c.trace.freesp16Carried;
            all.liveSp16 |= c.trace.liveSp16;
        }
    const App family = familyApp(all);

    if (state_->hint)
    {
        for (auto& c : chunks)
            if (c.foreign)
                c.source = *state_->hint;
        report_.basis = "the folder it was in";
    }
    else
    {
        // Each chunk by its own content. A build of this app from before the mark (the stick releases) wrote none: it
        // saved the chunks it rewrote without it and carried the others as they were, so any unmarked chunk may be one it
        // saved last, the user's edits in it included. Only a shape this app drops on every save (Trace::strong, since
        // v0.0.3) says that another app saved the chunk since; every other chunk is read as this app's, exactly as before
        // this facility, even when it shows a value of theirs this app keeps (it may have kept it through its own save).
        bool theirs = false, ours = false;
        for (auto& c : chunks)
            if (c.foreign)
            {
                c.source = c.trace.strong() ? family : App::DriftOs;
                (c.source == App::DriftOs ? ours : theirs) = true;
            }
        const bool marked = std::any_of(chunks.begin(), chunks.end(), [](const auto& c) { return c.marked; });
        report_.basis = marked ? "the parts another app saved since" : "its content";
        if (theirs && ours)
            report_.add(Severity::Info, "",
                        "only the parts that show " + std::string(displayName(family)) +
                            " data were converted: the others may be this app's and were read as they are (open it "
                            "from that app's folder to convert all of it)");
    }

    for (const auto& c : chunks)
        if (c.foreign && c.source != App::DriftOs)
        {
            report_.source = c.source;
            break;
        }
}

void OpenAdapter::convert(int chunk, store::cbor::Value& value)
{
    if (slotOf(chunk) >= kChunks)
        return;
    auto& c = state_->chunks[slotOf(chunk)];
    convertRaw(c.source, chunk, value, c.report);
}

void OpenAdapter::finish(model::Project& project)
{
    auto& chunks = state_->chunks;
    bool family = false;
    // The track inserts that held one of freesp16's effects 15–20, converted here, in some scene: bit n − 15.
    std::array<std::array<unsigned, base::kInsertsPerTrack>, base::kTracks> converted {};
    for (int s = 0; s < base::kScenes; ++s)
    {
        auto& c = chunks[slotOf(s)];
        if (! c.foreign || c.source == App::DriftOs)
            continue;
        auto& scene = project.scenes[static_cast<std::size_t>(s)];
        std::array<std::array<model::EffectType, base::kInsertsPerTrack>, base::kTracks> before {};
        for (int t = 0; t < base::kTracks; ++t)
            for (int u = 0; u < base::kInsertsPerTrack; ++u)
                before[t][u] = scene.tracks[static_cast<std::size_t>(t)].insertFx[static_cast<std::size_t>(u)].type;
        convertScene(c.source, scene, s, c.trace, c.report);
        for (int t = 0; t < base::kTracks; ++t)
            for (int u = 0; u < base::kInsertsPerTrack; ++u)
            {
                const auto now = scene.tracks[static_cast<std::size_t>(t)].insertFx[static_cast<std::size_t>(u)].type;
                const int n = static_cast<int>(before[t][u]);
                if (now != before[t][u] && now != model::EffectType::Off && n >= 15 && n <= 20)
                    converted[t][u] |= 1u << (n - 15);
            }
        family |= isFamily(c.source);
        if (c.trace.driftOs && isFamily(c.source))
            c.report.add(Severity::Info, sceneWhere(s),
                         "kept settings this app had saved before " + std::string(displayName(c.source)) +
                             " (it kept them unread)");
    }
    if (auto& c = chunks[slotOf(-1)]; c.foreign && c.trace.driftOs && isFamily(c.source))
        c.report.add(Severity::Info, "PROJECT",
                     "kept settings this app had saved before " + std::string(displayName(c.source)) +
                         " (it kept them unread)");
    if (family)
        sources::familyNotes(report_);
    for (auto& c : chunks)
        if (c.foreign && c.source != App::DriftOs)
        {
            ++report_.convertedChunks;
            report_.merge(c.report);
        }

    // A learned control or a strip target is a parameter key, of one track or of the selected one. ATTACK has this app's
    // times in every converted scene. A knob of an insert that held one of freesp16's effects (fx1.p4): it moves this
    // app's knob there, by another law or with no counterpart of theirs (the gravest of every scene and track it
    // reaches).
    const auto target = [&](const std::string& what, const std::string& key, int track)
    {
        const auto whose = track < 0 ? std::string(" of the selected track") : " of TRACK " + std::to_string(track + 1);
        if (key == "env.attack")
        {
            if (family)
                report_.add(Severity::Approx, "PROJECT", what + " moves ATTACK" + whose + ", whose times are this app's here");
            return;
        }
        constexpr std::string_view kKnobKey = "fxU.pK"; // insert U, knob K
        if (key.size() != kKnobKey.size() || ! key.starts_with("fx") || key[3] != '.' || key[4] != 'p')
            return;
        const int unit = key[2] - '1', knob = key[5] - '1';
        if (unit < 0 || unit >= base::kInsertsPerTrack || knob < 0 || knob >= base::kKnobs)
            return;
        auto fate = sources::KnobFate::Same;
        int theirs = 0;
        for (int t = 0; t < base::kTracks; ++t)
            if (track < 0 || track == t)
                for (int n = 15; n <= 20; ++n)
                    if ((converted[t][unit] & (1u << (n - 15))) != 0)
                        if (const auto f = sources::freesp16Knob(n, knob); f > fate)
                            fate = f, theirs = n;
        if (fate == sources::KnobFate::Dropped)
            report_.add(Severity::Lost, "PROJECT",
                        what + " moved " + key + whose + ", a knob of freesp16's " + sources::freesp16EffectName(theirs) +
                            " this app does not have: it moves this app's knob there");
        else if (fate == sources::KnobFate::Changed)
            report_.add(Severity::Approx, "PROJECT",
                        what + " moves " + key + whose + " of freesp16's " + sources::freesp16EffectName(theirs) +
                            ", converted: its law changed");
    };
    for (const auto& m : project.midiLearn)
        target("MIDI LEARN (CC " + std::to_string(m.controller) + ")", m.param, m.track);
    for (int bank = 0; bank < model::kRibbonUserSets; ++bank)
        for (const auto& item : project.ribbon.user[static_cast<std::size_t>(bank)])
            target("TOUCH STRIP USER " + std::to_string(bank + 1), item.target, -1);
    for (const auto& item : project.ribbon.aftertouch)
        target("AFTERTOUCH", item.target, -1);

    // A project imported from a stock file by an importer before store::kStockMixerLockImporter: the store reads its
    // VOLUME and SEND AMOUNT locks as the unit does (openBundle, after this), whichever app the chunks are read as.
    // freesp16 and LiveSP16 read the stock file's words 13 and 15 the other way round, as this app's importers 3–11
    // did, and stamp their imports with importer 3 (at their pins), so their locks move with this app's, a lock added
    // by hand included. Should one of them read the two as the unit does, its imports must not move: set
    // Scene::stockMixerLocks on their scenes here (README: origin.importer alone cannot tell the apps apart).
    if (store::importedBeforeStockMixerLocks(project))
    {
        int scenes = 0;
        for (const auto& scene : project.scenes)
            if (! scene.stockMixerLocks)
            {
                auto moved = std::make_unique<model::Scene>(scene); // the store's own rule, on a copy
                scenes += store::swapStockMixerLocks(*moved, scene) ? 1 : 0;
            }
        if (scenes > 0)
            report_.add(Severity::Info, "PROJECT",
                        "VOLUME and SEND AMOUNT step locks trade places in " + std::to_string(scenes) +
                            (scenes == 1 ? " scene" : " scenes") +
                            ", as the unit plays the stock project it was imported from (its importer, version " +
                            std::to_string(project.origin.importer) +
                            ", read them the other way round; a lock added by hand moves too)");
    }

    // OFFSET: the store reads each scene saved without Scene::stockOffsets as counting 1/24 step and doubles it to
    // this app's 1/48 (openBundle, after this), as freesp16 and LiveSP16 count it at their pins (kOffsetsPerStep 24)
    // and this app did before. A whole step (±24) becomes ±47, the most OFFSET reaches here: 1/48 step short.
    int wholeSteps = 0;
    const auto whole = [](double v) { return std::abs(v) >= 24.0; };
    for (const auto& scene : project.scenes)
    {
        if (scene.stockOffsets)
            continue;
        for (const auto& track : scene.tracks)
        {
            wholeSteps += whole(track.seq.offset) ? 1 : 0;
            for (const auto& lane : track.motion)
                if (lane.param == "seq.offset")
                    for (const auto& point : lane.points)
                        wholeSteps += whole(point.value) ? 1 : 0;
        }
        for (const auto& pattern : scene.patterns)
        {
            for (const auto& lock : pattern.locks)
                wholeSteps += lock.slot == model::LockSlot::Offset && whole(lock.value) ? 1 : 0;
            for (const auto& cells : pattern.cells)
                for (const auto& cell : cells)
                    wholeSteps += whole(cell.offset) ? 1 : 0;
        }
    }
    if (wholeSteps > 0)
        report_.add(Severity::Approx, "PROJECT",
                    "OFFSET: " + std::to_string(wholeSteps) +
                        (wholeSteps == 1 ? " value of a whole step (±24 in 1/24 step) is"
                                         : " values of a whole step (±24 in 1/24 step) are") +
                        " ±47 in 1/48 step here, the most OFFSET reaches");

    // SWING: the store reads a project saved without ProjectSettings::stockSwing as counting % of a step, as freesp16 and
    // LiveSP16 count it at their pins (0–75), and shows it as the unit's % (openBundle, after this): three times the
    // number, the same timing. A stock import of theirs holds the stock file's own number and keeps it.
    if (! project.settings.stockSwing)
        if (const int swing = store::swingFromEarlierBuild(project); swing != project.settings.swing)
            report_.add(Severity::Info, "PROJECT",
                        "SWING " + std::to_string(project.settings.swing) + " % of a step shows as " +
                            std::to_string(swing) + " %, as the unit counts it (100 % = a third of a step)");
}

App OpenAdapter::chunkSource(int chunk) const noexcept
{
    return slotOf(chunk) < kChunks ? state_->chunks[slotOf(chunk)].source : App::DriftOs;
}
} // namespace services::universal
