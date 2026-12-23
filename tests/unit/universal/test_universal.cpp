// UNIVERSAL PROJECT LOADING (services/universal): the writer mark, which app wrote a chunk, each source app's
// conversions and OPEN's import of a bundle from another app's folder. The foreign bundles are written by hand the way
// freesp16 and LiveSP16 write them (their tags, no writer mark).
#include "model/EnvTime.h"
#include "model/LfoLaw.h"
#include "model/Scales.h"
#include "services/store/AtomicWriter.h"
#include "services/store/Bundle.h"
#include "services/universal/RawTree.h"
#include "services/universal/Universal.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <optional>
#include <cmath>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace fs = std::filesystem;
namespace cbor = services::store::cbor;
namespace store = services::store;
namespace u = services::universal;
using cbor::Value;
using services::universal::raw::tag;

namespace
{
fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "universal" / name;
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

void writeBytes(const fs::path& p, const cbor::Bytes& bytes)
{
    std::ofstream out(p, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}
std::string readText(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

Value map(std::initializer_list<std::pair<int, Value>> entries)
{
    Value v(cbor::Map {});
    for (const auto& [k, x] : entries)
        v.set(k, x);
    return v;
}
Value ints(std::initializer_list<int> values)
{
    cbor::Array a;
    for (const int x : values)
        a.emplace_back(x);
    return Value(std::move(a));
}

// A bundle as another app writes it: the same manifest, no writer mark (unless the chunk is in `marked`).
void writeBundle(const fs::path& dir, const Value& project, const std::map<int, Value>& scenes,
                 const std::set<int>& marked = {})
{
    fs::create_directories(dir);
    cbor::Array entries;
    const auto put = [&](const std::string& file, int schema, const Value& v, bool mark)
    {
        const auto bytes = cbor::encode(v);
        writeBytes(dir / file, bytes);
        Value e = map({{1, Value(file)},
                       {2, Value(schema)},
                       {3, Value(static_cast<unsigned long long>(bytes.size()))},
                       {4, Value(static_cast<unsigned long long>(store::crc32c(bytes)))}});
        if (mark)
        {
            e.set(store::kEntryWriterKey, Value(store::kWriter));
            e.set(store::kEntryWriterRevisionKey, Value(store::kWriterRevision));
        }
        entries.push_back(std::move(e));
    };
    put("project.cbor", store::kProjectSchema, project, marked.contains(-1));
    for (int s = 0; s < base::kScenes; ++s)
    {
        const auto it = scenes.find(s);
        put(store::sceneChunkName(s), store::kSceneSchema, it != scenes.end() ? it->second : Value(cbor::Map {}),
            marked.contains(s));
    }
    writeBytes(dir / "manifest.cbor", cbor::encode(map({{1, Value(store::kBundleFormat)},
                                                        {2, Value(store::kBundleSchema)},
                                                        {3, Value("2")},
                                                        {4, Value(std::move(entries))}})));
}

std::vector<Value> manifestEntries(const fs::path& dir)
{
    std::ifstream in(dir / "manifest.cbor", std::ios::binary);
    std::ostringstream text; // (not istreambuf_iterator: GCC 13 -O3 sees a null streambuf in its inlined sbumpc)
    text << in.rdbuf();
    const std::string s = text.str();
    const auto bytes = std::as_bytes(std::span(s.data(), s.size()));
    auto v = cbor::decode(bytes);
    REQUIRE(v);
    return v.value().find(4)->asArray();
}

struct Opened
{
    std::unique_ptr<model::Project> project;
    u::Report report;
};
Opened open(const fs::path& dir, std::optional<u::App> hint = std::nullopt)
{
    u::OpenAdapter adapter(hint);
    auto r = store::openBundle(dir, {.threads = 2, .adapter = &adapter});
    REQUIRE(r);
    return {std::move(r.value().project), adapter.report()};
}

// Scene chunk builders: one track, one pattern, an insert.
Value track(int index, Value t) { return map({{tag<&model::Scene::tracks>(), map({{index, std::move(t)}})}}); }
Value withPattern(Value scene, int index, Value pattern)
{
    scene.set(tag<&model::Scene::patterns>(), map({{index, std::move(pattern)}}));
    return scene;
}
Value padScale(int type, int key, int theirArea) // their AREA at their tag 4
{
    return map({{tag<&model::Track::padScale>(),
                 map({{tag<&model::PadScale::type>(), Value(type)},
                      {tag<&model::PadScale::keyShift>(), Value(key)},
                      {4, Value(theirArea)}})}});
}
// A freesp16 TRACK LENGTH (Pattern 7, an array of 16): the shape that says freesp16 wrote the chunk.
Value freesp16Pattern(int track0Length, int patternLength = 16)
{
    std::initializer_list<int> lengths = {track0Length, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    return map({{tag<&model::Pattern::length>(), Value(patternLength)}, {7, ints(lengths)}});
}

// A note whose text holds `text`.
bool noted(const u::Report& r, u::Severity s, std::string_view text)
{
    return std::any_of(r.notes.begin(), r.notes.end(),
                       [&](const u::Note& n) { return n.severity == s && n.what.find(text) != std::string::npos; });
}

constexpr int kIonian = 1;
} // namespace

TEST_CASE("universal: every chunk a save writes carries this app's mark", "[universal][mark]")
{
    const auto dir = scratch("mark");
    auto p = model::newProject();
    REQUIRE(store::saveBundle(*p, dir / "A.sixteen"));
    for (const auto& e : manifestEntries(dir / "A.sixteen"))
    {
        CHECK(store::writtenByThisApp(e));
        CHECK(e.find(store::kEntryWriterRevisionKey)->asInt() == store::kWriterRevision);
    }
    const auto markedIn = [&](const fs::path& b)
    {
        int n = 0;
        for (const auto& e : manifestEntries(b))
            n += store::writtenByThisApp(e);
        return n;
    };
    const auto marked = [&](const fs::path& b, const std::string& file)
    {
        for (const auto& e : manifestEntries(b))
            if (e.find(1) != nullptr && e.find(1)->asText() == file)
                return store::writtenByThisApp(e);
        return false;
    };

    // A chunk a save carries over keeps its entry as it was: an unmarked one (another app's, or this app's from before
    // the mark) stays unmarked and unchanged; a chunk the save rewrites carries the mark.
    writeBundle(dir / "B.sixteen", Value(cbor::Map {}),
                {{3, withPattern(track(0, map({})), 0, freesp16Pattern(8))}, {4, track(0, map({}))}}, {0, 1, 2});
    const auto third = readText(dir / "B.sixteen" / store::sceneChunkName(3));
    auto opened = store::openBundle(dir / "B.sixteen");
    REQUIRE(opened);
    store::SaveOptions projectOnly;
    projectOnly.dirty = store::Dirty::none();
    projectOnly.dirty.project = true;
    REQUIRE(store::saveBundle(*opened.value().project, dir / "B.sixteen", projectOnly));
    CHECK(markedIn(dir / "B.sixteen") == 4);
    CHECK(marked(dir / "B.sixteen", "project.cbor"));
    CHECK_FALSE(marked(dir / "B.sixteen", store::sceneChunkName(3)));
    CHECK(readText(dir / "B.sixteen" / store::sceneChunkName(3)) == third);

    // A bundle of this app's from before the mark: a save with no edit writes every chunk as it was, unmarked.
    writeBundle(dir / "P.sixteen", Value(cbor::Map {}),
                {{0, track(0, map({{28, Value(5)}}))}, {1, track(0, padScale(kIonian, 0, -16))}});
    const std::vector<std::string> files {"project.cbor", store::sceneChunkName(0), store::sceneChunkName(1)};
    std::vector<std::string> was;
    for (const auto& f : files)
        was.push_back(readText(dir / "P.sixteen" / f));
    auto mine = store::openBundle(dir / "P.sixteen");
    REQUIRE(mine);
    REQUIRE(store::saveBundle(*mine.value().project, dir / "P.sixteen", {.dirty = store::Dirty::none()}));
    CHECK(markedIn(dir / "P.sixteen") == 0);
    for (std::size_t i = 0; i < files.size(); ++i)
        CHECK(readText(dir / "P.sixteen" / files[i]) == was[i]);
}

TEST_CASE("universal: which app wrote a bundle", "[universal][detect]")
{
    const auto dir = scratch("detect");
    SECTION("a freesp16 shape converts its chunk; the folder's hint converts every unmarked chunk")
    {
        writeBundle(dir / "F.sixteen", Value(cbor::Map {}), {{0, withPattern(Value(cbor::Map {}), 0, freesp16Pattern(8))}});
        const auto o = open(dir / "F.sixteen");
        CHECK(o.report.source == u::App::Freesp16);
        CHECK(o.report.convertedChunks == 1);
        CHECK(o.project->scenes[0].stockEnvelopeTiming == true);
        CHECK_FALSE(o.project->scenes[5].stockEnvelopeTiming.has_value()); // shows nothing: may be this app's
        CHECK(noted(o.report, u::Severity::Info, "only the parts that show freesp16 data"));
        const auto h = open(dir / "F.sixteen", u::App::Freesp16);
        CHECK(h.report.convertedChunks == 1 + base::kScenes);
        CHECK(h.project->scenes[5].stockEnvelopeTiming == true);
        CHECK_FALSE(noted(h.report, u::Severity::Info, "only the parts"));
    }
    SECTION("a LiveSP16 shape")
    {
        const auto slices = map({{tag<&model::Track::slices>(), map({{4, ints({3, -1, 21})}})}});
        writeBundle(dir / "L.sixteen", Value(cbor::Map {}), {{1, track(2, slices)}});
        const auto o = open(dir / "L.sixteen");
        CHECK(o.report.source == u::App::LiveSp16);
        CHECK_FALSE(o.project->scenes[1].tracks[2].slices.padOffset.has_value());
        // SLICE COLOUR is this app's colours: the same palette, LiveSP16's lowest four bits of an index.
        CHECK(o.project->scenes[1].tracks[2].slices.colours == std::vector<std::int64_t> {3, -1, 5});
        CHECK(o.report.count(u::Severity::Lost) == 0);
        // This app's colours (6), kept unread there: LiveSP16's own replace them, all automatic ones too.
        const auto both = [](Value theirs)
        {
            return map({{tag<&model::Track::slices>(),
                         map({{4, std::move(theirs)}, {tag<&model::SliceSettings::colours>(), ints({7, 7, 7})}})}});
        };
        writeBundle(dir / "L2.sixteen", Value(cbor::Map {}),
                    {{0, map({{tag<&model::Scene::tracks>(), map({{0, both(ints({1, 2}))}, {1, both(ints({-1, -1}))}})}})}});
        const auto l2 = open(dir / "L2.sixteen");
        CHECK(l2.report.source == u::App::LiveSp16);
        CHECK(l2.project->scenes[0].tracks[0].slices.colours == std::vector<std::int64_t> {1, 2});
        CHECK(l2.project->scenes[0].tracks[1].slices.colours.empty());
        CHECK(noted(l2.report, u::Severity::Info, "LiveSP16's replace"));
    }
    SECTION("a member only this app writes: an older bundle of this app's, read as it is")
    {
        auto scene = Value(cbor::Map {});
        scene.set(tag<&model::Scene::stockEnvelopeTiming>(), Value(false));
        scene.set(tag<&model::Scene::tracks>(),
                  map({{0, map({{tag<&model::Track::lfo>(), map({{tag<&model::Lfo::speed>(), Value(64.0)}})}})}}));
        writeBundle(dir / "H.sixteen", Value(cbor::Map {}), {{0, scene}});
        const auto o = open(dir / "H.sixteen");
        CHECK(o.report.source == u::App::DriftOs);
        CHECK_FALSE(o.report.converted());
        CHECK(o.project->scenes[0].tracks[0].lfo.speed == 64.0);
        // Converted by its folder, the report says that such a member (here a bus's device order) was kept.
        for (const int member : {tag<&model::Scene::sendOrder>(), tag<&model::Scene::masterOrder>()})
        {
            writeBundle(dir / "H2.sixteen", Value(cbor::Map {}), {{0, map({{member, ints({1, 0})}})}});
            CHECK(noted(open(dir / "H2.sixteen", u::App::Freesp16).report, u::Severity::Info, "kept settings this app had saved"));
        }
    }
    SECTION("slice sounds are such a member: kept, and said so, when freesp16 saved the scene since")
    {
        const auto slices = map({{tag<&model::SliceSettings::sounds>(), Value(cbor::Array {map({{2, Value(700)}})})}});
        writeBundle(dir / "S.sixteen", Value(cbor::Map {}),
                    {{0, withPattern(track(0, map({{tag<&model::Track::slices>(), slices}})), 0, freesp16Pattern(8))}});
        const auto o = open(dir / "S.sixteen");
        CHECK(o.report.source == u::App::Freesp16);
        CHECK(noted(o.report, u::Severity::Info, "kept settings this app had saved before freesp16"));
        REQUIRE(o.project->scenes[0].tracks[0].slices.sounds.size() == 1);
        CHECK(o.project->scenes[0].tracks[0].slices.sounds[0].pitchCents == 700);
    }
    SECTION("nothing shows: read as this app's; the folder's hint converts it")
    {
        const auto lfo = map({{tag<&model::Track::lfo>(), map({{tag<&model::Lfo::speed>(), Value(64.0)}})}});
        writeBundle(dir / "N.sixteen", Value(cbor::Map {}), {{0, track(0, lfo)}});
        CHECK_FALSE(open(dir / "N.sixteen").report.converted());
        const auto o = open(dir / "N.sixteen", u::App::Freesp16);
        CHECK(o.report.source == u::App::Freesp16);
        CHECK(o.project->scenes[0].tracks[0].lfo.speed == Catch::Approx(38.5));
        CHECK(open(dir / "N.sixteen", u::App::DriftOs).report.converted() == false);
    }
    SECTION("this app saved the bundle; unmarked scenes since: theirs only by their own shape")
    {
        // Scene 0 shows freesp16's TRACK LENGTH; scene 1 shows nothing (a build of this app from before the mark
        // rewrites a scene without it too); scene 2 is marked.
        const auto lfo = map({{tag<&model::Track::lfo>(), map({{tag<&model::Lfo::speed>(), Value(64.0)}})}});
        std::set<int> marked {-1};
        for (int s = 2; s < base::kScenes; ++s)
            marked.insert(s);
        writeBundle(dir / "M.sixteen", Value(cbor::Map {}),
                    {{0, withPattern(track(0, lfo), 0, freesp16Pattern(8))}, {1, track(0, lfo)}, {2, track(0, lfo)}},
                    marked);
        u::OpenAdapter adapter;
        auto r = store::openBundle(dir / "M.sixteen", {.adapter = &adapter});
        REQUIRE(r);
        CHECK(adapter.chunkSource(0) == u::App::Freesp16);
        CHECK(adapter.chunkSource(1) == u::App::DriftOs);
        CHECK(adapter.chunkSource(2) == u::App::DriftOs);
        CHECK(adapter.report().convertedChunks == 1);
        CHECK(r.value().project->scenes[0].tracks[0].lfo.speed == Catch::Approx(38.5));
        CHECK(r.value().project->scenes[1].tracks[0].lfo.speed == 64.0);
        CHECK(r.value().project->scenes[2].tracks[0].lfo.speed == 64.0);
        CHECK(noted(adapter.report(), u::Severity::Info, "only the parts"));
        // Every unmarked chunk converted: nothing was left as this app's, so no such note.
        std::set<int> rest {-1};
        for (int s = 1; s < base::kScenes; ++s)
            rest.insert(s);
        writeBundle(dir / "M2.sixteen", Value(cbor::Map {}), {{0, withPattern(track(0, lfo), 0, freesp16Pattern(8))}},
                    rest);
        const auto m2 = open(dir / "M2.sixteen");
        CHECK(m2.report.convertedChunks == 1);
        CHECK_FALSE(noted(m2.report, u::Severity::Info, "only the parts"));
    }
    SECTION("the folder's hint converts only the unmarked chunks: a marked one is this app's")
    {
        // This app saved the bundle, then freesp16 rewrote scene 2 (it drops the mark of what it rewrites).
        const auto lfo = map({{tag<&model::Track::lfo>(), map({{tag<&model::Lfo::speed>(), Value(64.0)}})}});
        writeBundle(dir / "W.sixteen", Value(cbor::Map {}), {{0, track(0, lfo)}, {1, track(0, lfo)}}, {0});
        const auto w = open(dir / "W.sixteen", u::App::Freesp16);
        CHECK(w.project->scenes[0].tracks[0].lfo.speed == 64.0);
        CHECK(w.project->scenes[1].tracks[0].lfo.speed == Catch::Approx(38.5));
        CHECK(w.report.convertedChunks == base::kScenes); // project.cbor and the 15 unmarked scenes
    }
    SECTION("Track 28: freesp16's DIRECT OUT or this app's MASTER KEY FOLLOW")
    {
        const auto at28 = [](int v) { return map({{28, Value(v)}}); };
        // 5 (channel 1) only freesp16 writes, but this app reads it into MASTER KEY FOLLOW unchecked and keeps it
        // through its own save: alone it converts nothing (read as before this facility). From freesp16's folder it is
        // freesp16's DIRECT OUT, moved to this app's.
        writeBundle(dir / "O.sixteen", Value(cbor::Map {}), {{0, track(0, at28(5))}});
        const auto o = open(dir / "O.sixteen");
        CHECK_FALSE(o.report.converted());
        CHECK(o.project->scenes[0].tracks[0].masterKeyFollow == 5);
        CHECK(o.project->scenes[0].tracks[0].directOut == model::DirectOut::Off);
        const auto of = open(dir / "O.sixteen", u::App::Freesp16);
        CHECK(of.project->scenes[0].tracks[0].directOut == model::DirectOut::Ch1);
        CHECK(of.project->scenes[0].tracks[0].masterKeyFollow == 0);
        // It still says which app of the pair converted chunks are: a pair's shape elsewhere (their MIDI AREA) is
        // freesp16's then, and the scene with DIRECT OUT 5 alone is read as it is.
        const auto midiArea = track(0, map({{tag<&model::Track::midiScale>(), map({{4, Value(1)}})}}));
        writeBundle(dir / "O2.sixteen", Value(cbor::Map {}), {{0, track(0, at28(5))}, {1, midiArea}});
        const auto o2 = open(dir / "O2.sixteen");
        CHECK(o2.report.source == u::App::Freesp16);
        CHECK(o2.report.convertedChunks == 1);
        CHECK(o2.project->scenes[0].tracks[0].masterKeyFollow == 5);
        writeBundle(dir / "O3.sixteen", Value(cbor::Map {}), {{1, midiArea}});
        CHECK(open(dir / "O3.sixteen").report.source == u::App::Freesp16Family);
        // 2 alone shows nobody: this app's MASTER KEY FOLLOW OFF.
        writeBundle(dir / "K.sixteen", Value(cbor::Map {}), {{0, track(0, at28(2))}});
        const auto k = open(dir / "K.sixteen");
        CHECK_FALSE(k.report.converted());
        CHECK(k.project->scenes[0].tracks[0].masterKeyFollow == 2);
        // From freesp16's folder, 2 is DIRECT OUT 3-4, and it replaces the DIRECT OUT this app had saved (kept there
        // unread); with no 28 there, freesp16 played it OFF.
        auto both = at28(2);
        both.set(tag<&model::Track::directOut>(), Value(7));
        auto stale = map({{tag<&model::Track::directOut>(), Value(7)}});
        writeBundle(dir / "F2.sixteen", Value(cbor::Map {}),
                    {{0, map({{tag<&model::Scene::tracks>(), map({{0, both}, {1, stale}})}})}});
        const auto f = open(dir / "F2.sixteen", u::App::Freesp16);
        CHECK(f.project->scenes[0].tracks[0].directOut == model::DirectOut::Pair34);
        CHECK(f.project->scenes[0].tracks[0].masterKeyFollow == 0);
        CHECK(f.project->scenes[0].tracks[1].directOut == model::DirectOut::Off);
        // Either app's (LiveSP16 keeps this app's 28 unread): MASTER KEY FOLLOW kept, with a note.
        const auto e = open(dir / "K.sixteen", u::App::Freesp16Family);
        CHECK(e.project->scenes[0].tracks[0].masterKeyFollow == 2);
        CHECK(e.project->scenes[0].tracks[0].directOut == model::DirectOut::Off);
        CHECK(e.report.count(u::Severity::Info) >= 1);
    }
    SECTION("Pattern 7 as booleans (an unreleased build of this app's MIDI FX OFF) is not freesp16's TRACK LENGTH")
    {
        cbor::Array off;
        for (int i = 0; i < base::kTracks; ++i)
            off.emplace_back(i == 2);
        writeBundle(dir / "X.sixteen", Value(cbor::Map {}),
                    {{0, withPattern(Value(cbor::Map {}), 0, map({{7, Value(std::move(off))}}))},
                     {1, withPattern(Value(cbor::Map {}), 0, map({{7, Value(cbor::Array {})}}))}});
        CHECK_FALSE(open(dir / "X.sixteen").report.converted());
    }
    SECTION("their member this app keeps unread converts nothing without the folder's hint")
    {
        // A pre-mark save of this app's may have kept it: the scene's own LFO SPEED stays this app's.
        auto t = padScale(kIonian, 0, -16);
        t.set(tag<&model::Track::lfo>(), map({{tag<&model::Lfo::speed>(), Value(64.0)}}));
        const auto scene = track(0, t);
        writeBundle(dir / "C.sixteen", map({{tag<&model::Project::settings>(),
                                             map({{tag<&model::ProjectSettings::masterKey>(), Value(3)}})}}),
                    {{0, scene}});
        CHECK_FALSE(open(dir / "C.sixteen").report.converted());
        writeBundle(dir / "D.sixteen", Value(cbor::Map {}), {{0, scene}});
        const auto d = open(dir / "D.sixteen");
        CHECK_FALSE(d.report.converted());
        CHECK(d.project->scenes[0].tracks[0].lfo.speed == 64.0);
        const auto h = open(dir / "D.sixteen", u::App::Freesp16Family);
        CHECK(h.report.converted());
        CHECK(h.project->scenes[0].tracks[0].lfo.speed == Catch::Approx(38.5));
    }
}

TEST_CASE("universal: SCALE AREA as this app's page and key", "[universal][scale]")
{
    const auto dir = scratch("scale");
    const auto areaOf = [&](int type, int key, int area)
    {
        writeBundle(dir / "S.sixteen", Value(cbor::Map {}), {{0, track(0, padScale(type, key, area))}});
        auto o = open(dir / "S.sixteen", u::App::Freesp16);
        fs::remove_all(dir / "S.sixteen");
        return std::pair(o.project->scenes[0].tracks[0].padScale, o.report);
    };
    const auto theirPads = [](int type, int key, int area)
    {
        std::array<int, base::kPads> t {};
        for (int p = 0; p < base::kPads; ++p)
            t[static_cast<std::size_t>(p)] = model::scales::degreeSemitones(p + area, model::scales::scaleMask(type)) + key;
        return t;
    };
    const auto ourPads = [](const model::PadScale& s)
    {
        std::array<int, base::kPads> t {};
        for (int p = 0; p < base::kPads; ++p)
            t[static_cast<std::size_t>(p)] =
                model::scales::padSemitones(p, model::scales::scaleMask(s.type), s.keyShift, s.windowOffset);
        return t;
    };

    auto [a, ra] = areaOf(kIonian, 0, -16); // a page down
    CHECK(a.windowOffset == -1);
    CHECK(a.keyShift == 0);
    CHECK(a.unknown.fields.empty());
    CHECK(ourPads(a) == theirPads(kIonian, 0, -16));

    auto [b, rb] = areaOf(kIonian, 0, -7); // an octave of Ionian: the key moves instead
    CHECK(b.windowOffset == 0);
    CHECK(b.keyShift == -12);
    CHECK(ourPads(b) == theirPads(kIonian, 0, -7));
    CHECK(rb.count(u::Severity::Approx) == 1); // only the stock timing's note (once an open)
    CHECK(noted(rb, u::Severity::Approx, "envelopes play this app's stock timing"));

    auto [c, rc] = areaOf(kIonian, 0, -12); // no page and key play it: the nearest, reported
    CHECK(rc.count(u::Severity::Approx) == 2); // and the stock timing's
    CHECK(ourPads(c) != theirPads(kIonian, 0, -12));

    // MIDI AREA: exactly degrees on page 0; their old page value is dropped.
    const auto midi = map({{tag<&model::Track::midiScale>(),
                            map({{tag<&model::MidiScale::type>(), Value(kIonian)}, {2, Value(1)}, {4, Value(-12)}})}});
    writeBundle(dir / "M.sixteen", Value(cbor::Map {}), {{0, track(0, midi)}});
    const auto o = open(dir / "M.sixteen", u::App::LiveSp16);
    const auto& m = o.project->scenes[0].tracks[0].midiScale;
    CHECK(m.position == 0);
    CHECK(m.degreeOffset == -12);
    CHECK(m.drumNotes == model::scales::kDefaultDrumNotes);
    CHECK(model::scales::midiFirstPadDegree(m.position, m.degreeOffset) == -12);

    // AREA 0 is not written: the AREA this app had saved (its degreeOffset, which they keep unread) goes; this app's
    // drum map at their tag 4 stays. The slice AREA this app had saved (padOffset) gives way to theirs.
    const auto stale = map({{tag<&model::Track::midiScale>(),
                             map({{tag<&model::MidiScale::type>(), Value(kIonian)},
                                  {tag<&model::MidiScale::degreeOffset>(), Value(5)}})},
                            {tag<&model::Track::slices>(),
                             map({{tag<&model::SliceSettings::windowOffset>(), Value(1)},
                                  {tag<&model::SliceSettings::padOffset>(), Value(3)}})}});
    const auto drums = map({{tag<&model::Track::midiScale>(),
                             map({{tag<&model::MidiScale::drumNotes>(), ints({36, 38, 42})},
                                  {tag<&model::MidiScale::degreeOffset>(), Value(4)}})}});
    writeBundle(dir / "Z.sixteen", Value(cbor::Map {}),
                {{0, map({{tag<&model::Scene::tracks>(), map({{0, stale}, {1, drums}})}})}});
    const auto z = open(dir / "Z.sixteen", u::App::Freesp16);
    const auto& zs = z.project->scenes[0];
    CHECK(zs.tracks[0].midiScale.degreeOffset == 0);
    CHECK_FALSE(zs.tracks[0].slices.padOffset.has_value());
    CHECK(zs.tracks[0].slices.windowOffset == 1);
    CHECK(zs.tracks[1].midiScale.drumNotes[1] == 38);
    CHECK(zs.tracks[1].midiScale.degreeOffset == 4);
    CHECK(noted(z.report, u::Severity::Info, "AREA 0 there"));
    CHECK(noted(z.report, u::Severity::Info, "SLICE AREA"));
}

TEST_CASE("universal: their preset marks and TRACK LENGTH", "[universal][raw]")
{
    const auto dir = scratch("raw");
    const auto mark = map({{tag<&model::PresetMark::name>(), Value("WIDE")},
                           {tag<&model::PresetMark::origin>(), Value(1)}});
    const auto slot = map({{tag<&model::EffectSlot::type>(), Value(1)},
                           {10, mark},
                           {tag<&model::EffectSlot::memory>(),
                            Value(cbor::Array {map({{tag<&model::EffectSettings::type>(), Value(2)}, {7, mark}})})}});
    auto scene = track(0, map({{tag<&model::Track::insertFx>(), map({{0, slot}})}}));
    scene = withPattern(std::move(scene), 2, freesp16Pattern(12));
    auto longer = withPattern(Value(cbor::Map {}), 0, freesp16Pattern(24));
    writeBundle(dir / "R.sixteen", Value(cbor::Map {}), {{0, scene}, {1, longer}});
    const auto o = open(dir / "R.sixteen");
    REQUIRE(o.report.source == u::App::Freesp16);
    const auto& fx = o.project->scenes[0].tracks[0].insertFx[0];
    CHECK(fx.preset.name == "WIDE");
    CHECK_FALSE(fx.shiftParams.has_value());
    REQUIRE(fx.memory.size() == 1);
    CHECK(fx.memory[0].preset.name == "WIDE");
    CHECK_FALSE(fx.memory[0].shiftParams.has_value());
    CHECK(o.project->scenes[0].patterns[2].loops.length[0] == 12);
    CHECK(o.project->scenes[0].patterns[2].loops.start[0] == 0);
    CHECK(o.project->scenes[0].patterns[2].loops.rate[0] == model::TrackRate::Sixteenth);
    CHECK(o.project->scenes[1].patterns[0].loops.length[0] == 0); // longer than the pattern: reported
    CHECK(o.report.count(u::Severity::Approx) >= 1);
}

TEST_CASE("universal: this app's members they keep unread, and the other app of the pair", "[universal][raw]")
{
    const auto dir = scratch("unread");
    const auto mark = map({{tag<&model::PresetMark::name>(), Value("OURS")}});
    // Track 1: this app's grid start, a DRUM MAP without its pad notes and a preset mark of this app's only; track 2:
    // a DRUM MAP with its notes (this app's: kept). Track 3: SYNC SPEED 129 with a lock at 128 and a lane at 129;
    // track 4: SYNC off with a lock at 0 (0.01 Hz there, slower than this app's slowest).
    const auto lane = [](double v)
    {
        return Value(cbor::Array {map({{tag<&model::MotionLane::param>(), Value("lfo.speed")},
                                       {tag<&model::MotionLane::points>(),
                                        Value(cbor::Array {map({{tag<&model::MotionPoint::value>(), Value(v)}})})}})});
    };
    auto scene = map({{tag<&model::Scene::tracks>(),
                       map({{0, map({{tag<&model::Track::slices>(),
                                      map({{tag<&model::SliceSettings::gridStart>(), Value(1000)}})},
                                     {tag<&model::Track::midiScale>(),
                                      map({{tag<&model::MidiScale::type>(), Value(model::scales::kDrumMap)}})},
                                     {tag<&model::Track::insertFx>(),
                                      map({{0, map({{tag<&model::EffectSlot::type>(), Value(1)},
                                                    {tag<&model::EffectSlot::preset>(), mark}})}})}})},
                            {1, map({{tag<&model::Track::midiScale>(),
                                      map({{tag<&model::MidiScale::type>(), Value(model::scales::kDrumMap)},
                                           {tag<&model::MidiScale::drumNotes>(), ints({36, 38})}})}})},
                            {2, map({{tag<&model::Track::lfo>(),
                                      map({{tag<&model::Lfo::speed>(), Value(129.0)}, {tag<&model::Lfo::sync>(), Value(true)},
                                           {tag<&model::Lfo::destination>(), Value("track.pan")}})},
                                     {tag<&model::Track::motion>(), lane(129.0)}})},
                            {3, map({{tag<&model::Track::lfo>(),
                                      map({{tag<&model::Lfo::speed>(), Value(64.0)},
                                           {tag<&model::Lfo::destination>(), Value("track.pan")}})}})}})}});
    const auto lock = [](int track, double v)
    {
        return map({{tag<&model::StepLock::step>(), Value(1)},
                    {tag<&model::StepLock::track>(), Value(track)},
                    {tag<&model::StepLock::slot>(), Value(static_cast<int>(model::LockSlot::LfoSpeed))},
                    {tag<&model::StepLock::value>(), Value(v)}});
    };
    scene = withPattern(std::move(scene), 0, map({{tag<&model::Pattern::locks>(), Value(cbor::Array {lock(2, 128.0), lock(3, 0.0)})}}));
    writeBundle(dir / "U.sixteen", Value(cbor::Map {}), {{0, scene}});
    const auto o = open(dir / "U.sixteen", u::App::Freesp16);
    const auto& s = o.project->scenes[0];
    CHECK(s.tracks[0].slices.gridStart == 0);
    CHECK(noted(o.report, u::Severity::Info, "the grid starts at the sample's start"));
    CHECK(s.tracks[0].midiScale.type == 0);
    CHECK(noted(o.report, u::Severity::Info, "DRUM MAP without its pad notes played CHROMATIC"));
    CHECK(s.tracks[1].midiScale.type == model::scales::kDrumMap);
    CHECK(s.tracks[1].midiScale.drumNotes[1] == 38);
    CHECK(s.tracks[0].insertFx[0].preset.name.empty());
    CHECK(noted(o.report, u::Severity::Info, "1 effect preset names this app had saved were dropped"));
    CHECK(s.tracks[2].lfo.speed == 127.0);
    CHECK(s.tracks[2].motion[0].points[0].value == 127.0);
    REQUIRE(s.patterns[0].locks.size() == 2);
    CHECK(s.patterns[0].locks[0].value == 127.0);
    CHECK(noted(o.report, u::Severity::Info, "LFO SPEED (SYNC): 3 values"));
    CHECK(s.patterns[0].locks[1].value == 127.0); // their 0.01 Hz: this app's slowest
    CHECK(noted(o.report, u::Severity::Approx, "LFO SPEED: 1 step locks or motion points"));

    // A bundle in freesp16's folder that LiveSP16 saved last (SLICE COLOUR, an array, which freesp16 keeps unread):
    // its colours are read. One in LiveSP16's folder with freesp16's TRACK LENGTH plays as LiveSP16 played it, without
    // (the LiveSP16 test case).
    auto colours = track(0, map({{tag<&model::Track::slices>(), map({{4, ints({3, -1})}})}}));
    writeBundle(dir / "L.sixteen", Value(cbor::Map {}), {{0, colours}});
    const auto l = open(dir / "L.sixteen", u::App::Freesp16);
    CHECK(l.project->scenes[0].tracks[0].slices.colours == std::vector<std::int64_t> {3, -1});
    CHECK_FALSE(l.project->scenes[0].tracks[0].slices.padOffset.has_value());
    writeBundle(dir / "F.sixteen", Value(cbor::Map {}), {{0, withPattern(Value(cbor::Map {}), 0, freesp16Pattern(8))}});
    const auto f = open(dir / "F.sixteen", u::App::LiveSp16);
    CHECK(f.project->scenes[0].patterns[0].loops.length[0] == model::Pattern {}.loops.length[0]);
}

TEST_CASE("universal: a bundle LiveSP16 saved plays as it played there", "[universal][raw]")
{
    const auto dir = scratch("livesp16");
    const auto fx = [](int type) { return map({{tag<&model::EffectSlot::type>(), Value(type)}}); };
    // Track 1: effect 16 in FX1 (freesp16's STEREO IMAGER or this app's TREMOLO), PLUGIN in FX2 and freesp16's DIRECT
    // OUT 5; track 2: 1 at 28 (this app's MASTER KEY FOLLOW, or freesp16's DIRECT OUT 1-2) and effect 15 in FX1, with a
    // learned control on its knob 4 (none in freesp16's LIMITER is converted here: the slot is OFF). SEND FX 22.
    // Pattern 1: freesp16's TRACK LENGTH.
    auto scene = map({{tag<&model::Scene::tracks>(),
                       map({{0, map({{tag<&model::Track::insertFx>(), map({{0, fx(16)}, {1, fx(14)}})}, {28, Value(5)}})},
                            {1, map({{tag<&model::Track::insertFx>(), map({{0, fx(15)}})}, {28, Value(1)}})}})},
                      {tag<&model::Scene::sendFx>(), fx(22)}});
    scene = withPattern(std::move(scene), 0, freesp16Pattern(8));
    const auto learned = map({{tag<&model::Project::midiLearn>(),
                               Value(cbor::Array {map({{tag<&model::MidiLearn::channel>(), Value(1)},
                                                       {tag<&model::MidiLearn::controller>(), Value(30)},
                                                       {tag<&model::MidiLearn::param>(), Value("fx1.p4")},
                                                       {tag<&model::MidiLearn::track>(), Value(1)}})})}});
    writeBundle(dir / "L.sixteen", learned, {{0, scene}});

    const auto l = open(dir / "L.sixteen", u::App::LiveSp16);
    const auto& s = l.project->scenes[0];
    CHECK(s.tracks[0].insertFx[0].type == model::EffectType::Off);
    CHECK(noted(l.report, u::Severity::Info, "effect 16 (freesp16's STEREO IMAGER, or this app's TREMOLO): LiveSP16"));
    CHECK(s.tracks[0].insertFx[1].type == model::EffectType::Plugin);
    CHECK(s.sendFx.type == model::EffectType::Off);
    CHECK(noted(l.report, u::Severity::Info, "effect 22: LiveSP16 has no such effect"));
    CHECK(s.tracks[0].directOut == model::DirectOut::Off);
    CHECK(s.tracks[0].masterKeyFollow == 0);
    CHECK(noted(l.report, u::Severity::Info, "DIRECT OUT that freesp16 had saved: LiveSP16 played the track"));
    CHECK(s.tracks[1].masterKeyFollow == 1);
    CHECK(noted(l.report, u::Severity::Info, "MASTER KEY FOLLOW FOLLOW kept"));
    CHECK(s.patterns[0].loops.length[0] == model::Pattern {}.loops.length[0]);
    CHECK(noted(l.report, u::Severity::Info, "PATTERN 1: TRACK LENGTH that freesp16 had saved: LiveSP16 played"));
    CHECK(s.tracks[1].insertFx[0].type == model::EffectType::Off);
    CHECK_FALSE(noted(l.report, u::Severity::Lost, "MIDI LEARN (CC 30)"));

    // The same chunk from freesp16's folder: its effects 15–20, its DIRECT OUT and its TRACK LENGTH.
    const auto f = open(dir / "L.sixteen", u::App::Freesp16);
    CHECK(f.project->scenes[0].tracks[0].insertFx[0].type == model::EffectType::StereoImager);
    CHECK(f.project->scenes[0].tracks[0].directOut == model::DirectOut::Ch1);
    CHECK(f.project->scenes[0].patterns[0].loops.length[0] == 8);
    CHECK_FALSE(noted(f.report, u::Severity::Info, "LiveSP16 has no such effect"));
    CHECK(noted(f.report, u::Severity::Lost, "MIDI LEARN (CC 30) moved fx1.p4 of TRACK 2, a knob of freesp16's LIMITER"));
}

TEST_CASE("universal: what the project chunk keeps, and controls aimed at a converted effect", "[universal][raw]")
{
    const auto dir = scratch("project-chunk");
    const auto learn = [](int cc, const char* param, int track)
    {
        return map({{tag<&model::MidiLearn::channel>(), Value(1)},
                    {tag<&model::MidiLearn::controller>(), Value(cc)},
                    {tag<&model::MidiLearn::param>(), Value(param)},
                    {tag<&model::MidiLearn::track>(), Value(track)}});
    };
    // This app's MASTER KEY in the project chunk (kept there unread by freesp16); learned controls; a strip target
    // (aftertouch's first) on ATTACK.
    const auto project =
        map({{tag<&model::Project::settings>(), map({{tag<&model::ProjectSettings::masterKey>(), Value(3)}})},
             {tag<&model::Project::midiLearn>(),
              Value(cbor::Array {learn(20, "fx1.p3", 0), learn(21, "fx2.p1", 0), learn(22, "fx1.p3", -1),
                                 learn(23, "fx1.p4", 0), learn(24, "fx1.p1", 0), learn(25, "fx1.p1", 1),
                                 learn(26, "env.attack", 2)})},
             {tag<&model::Project::ribbon>(),
              map({{tag<&model::RibbonSettings::aftertouch>(),
                    map({{0, map({{tag<&model::RibbonItem::target>(), Value("env.attack")}})}})}})}});
    // Track 1's FX1 is freesp16's LIMITER (15), converted (knob 1 the same, 3 by another law, 4 none here); its FX2 is
    // CHORUS, left as it is. Track 2's FX1 is freesp16's STEREO IMAGER (16): this app's port, every knob the same.
    // Track 1's LFO aims at ATTACK.
    const auto fx = [](int type) { return map({{tag<&model::EffectSlot::type>(), Value(type)}}); };
    const auto scene = map(
        {{tag<&model::Scene::tracks>(),
          map({{0, map({{tag<&model::Track::insertFx>(), map({{0, fx(15)}, {1, fx(1)}})},
                        {tag<&model::Track::lfo>(), map({{tag<&model::Lfo::destination>(), Value("env.attack")}})}})},
               {1, map({{tag<&model::Track::insertFx>(), map({{0, fx(16)}})}})}})}});
    writeBundle(dir / "P.sixteen", project, {{0, scene}});
    const auto o = open(dir / "P.sixteen", u::App::Freesp16);
    CHECK(o.project->scenes[0].tracks[0].insertFx[0].type == model::EffectType::Limiter);
    CHECK(std::any_of(o.report.notes.begin(), o.report.notes.end(),
                      [](const u::Note& n)
                      { return n.where == "PROJECT" && n.what.starts_with("kept settings this app had saved before freesp16"); }));
    const auto any = [&](const char* text)
    {
        return std::any_of(o.report.notes.begin(), o.report.notes.end(),
                           [&](const u::Note& n) { return n.what.find(text) != std::string::npos; });
    };
    CHECK(noted(o.report, u::Severity::Approx, "MIDI LEARN (CC 20) moves fx1.p3 of TRACK 1 of freesp16's LIMITER"));
    CHECK_FALSE(any("MIDI LEARN (CC 21)")); // CHORUS, not converted
    CHECK(noted(o.report, u::Severity::Approx, "MIDI LEARN (CC 22) moves fx1.p3 of the selected track"));
    CHECK(noted(o.report, u::Severity::Lost, "MIDI LEARN (CC 23) moved fx1.p4 of TRACK 1, a knob of freesp16's LIMITER"));
    CHECK_FALSE(any("MIDI LEARN (CC 24)")); // the same law
    CHECK_FALSE(any("MIDI LEARN (CC 25)")); // a port
    CHECK(noted(o.report, u::Severity::Approx, "MIDI LEARN (CC 26) moves ATTACK of TRACK 3"));
    CHECK(noted(o.report, u::Severity::Approx, "AFTERTOUCH moves ATTACK of the selected track"));
    CHECK(noted(o.report, u::Severity::Approx, "a modulation moves ATTACK, whose times are this app's here"));
    CHECK(o.project->settings.masterKey == 3);

    // Without this app's members in the project chunk, no such note.
    writeBundle(dir / "Q.sixteen", Value(cbor::Map {}), {{0, scene}});
    const auto q = open(dir / "Q.sixteen", u::App::Freesp16);
    CHECK(std::none_of(q.report.notes.begin(), q.report.notes.end(), [](const u::Note& n) { return n.where == "PROJECT"; }));
}

TEST_CASE("universal: LFO speed, envelope times and their locks", "[universal][laws]")
{
    const auto dir = scratch("laws");
    namespace env = model::ampenv;
    const auto stored = [](int index) { return env::storedFromIndex(env::EnvStage::Attack, static_cast<std::uint8_t>(index)); };
    auto t = map({{tag<&model::Track::lfo>(), map({{tag<&model::Lfo::speed>(), Value(64.0)},
                                                   {tag<&model::Lfo::destination>(), Value("track.pan")}})},
                  {tag<&model::Track::ampEnv>(), map({{tag<&model::AmpEnvelope::attack>(), Value(stored(111))}})},
                  {tag<&model::Track::motion>(),
                   Value(cbor::Array {map({{tag<&model::MotionLane::param>(), Value("lfo.speed")},
                                           {tag<&model::MotionLane::points>(),
                                            Value(cbor::Array {map({{tag<&model::MotionPoint::value>(), Value(64.0)}})})}})})}});
    auto synced = map({{tag<&model::Track::lfo>(), map({{tag<&model::Lfo::speed>(), Value(64.0)},
                                                        {tag<&model::Lfo::sync>(), Value(true)}})},
                       {tag<&model::Track::ampEnv>(), map({{tag<&model::AmpEnvelope::attack>(), Value(stored(98))},
                                                           {tag<&model::AmpEnvelope::sync>(), Value(true)}})}});
    auto scene = map({{tag<&model::Scene::tracks>(), map({{0, t}, {1, synced}})}});
    const auto lock = [](int track, model::LockSlot slot, double v)
    {
        return map({{tag<&model::StepLock::step>(), Value(3)},
                    {tag<&model::StepLock::track>(), Value(track)},
                    {tag<&model::StepLock::slot>(), Value(static_cast<int>(slot))},
                    {tag<&model::StepLock::value>(), Value(v)}});
    };
    scene = withPattern(std::move(scene), 0,
                        map({{tag<&model::Pattern::locks>(),
                              Value(cbor::Array {lock(0, model::LockSlot::Attack, 111.0), lock(0, model::LockSlot::LfoSpeed, 64.0),
                                                 lock(1, model::LockSlot::LfoSpeed, 64.0)})}}));
    writeBundle(dir / "E.sixteen", Value(cbor::Map {}), {{0, scene}});
    const auto o = open(dir / "E.sixteen", u::App::Freesp16);
    const auto& s = o.project->scenes[0];

    // LFO 64: 0.01·4000^(64/127) Hz there ≈ 0.654 Hz; here the knob that plays the same rate.
    const double theirHz = 0.01 * std::pow(4000.0, 64.0 / 127.0);
    CHECK(s.tracks[0].lfo.speed == Catch::Approx(38.5));
    CHECK(model::lfo::speedHz(static_cast<float>(s.tracks[0].lfo.speed)) == Catch::Approx(theirHz).epsilon(0.01));
    CHECK(s.tracks[0].motion[0].points[0].value == Catch::Approx(38.5));
    CHECK(s.tracks[1].lfo.speed == 64.0); // SYNC: the same divisions
    // ATTACK 111 played 4.0 s there (32 units of 125 ms); here, on the stock timing every converted scene gets, index
    // 111 plays the same 4.0 s (stock's ATTACK tail: one 125 ms unit an index from 98 to 111). With SYNC both scale by
    // 120 / BPM: their 98 (19 units, 2.375 s) is index 98 (2.375 s).
    const auto stockSeconds = [](int i)
    { return env::envSecondsExact(env::EnvStage::Attack, static_cast<std::uint8_t>(i), false, 120.0, true); };
    const auto nearest = [&](int i, double seconds)
    {
        const auto d = [&](int j) { return std::abs(std::log(stockSeconds(j) / seconds)); };
        return d(i) <= d(i - 1) && d(i) <= d(i + 1);
    };
    CHECK(env::indexFromStored(env::EnvStage::Attack, s.tracks[0].ampEnv.attack) == 111);
    CHECK(stockSeconds(111) == Catch::Approx(4.0));
    CHECK(nearest(111, 4.0));
    CHECK(env::indexFromStored(env::EnvStage::Attack, s.tracks[1].ampEnv.attack) == 98);
    CHECK(stockSeconds(98) == Catch::Approx(2.375));
    CHECK(nearest(98, 2.375));
    CHECK(s.tracks[1].ampEnv.sync);
    CHECK(s.stockEnvelopeTiming == true);
    // Index 60 is 1.0 s in both.
    CHECK(stockSeconds(60) == Catch::Approx(1.0));
    const auto& locks = s.patterns[0].locks;
    REQUIRE(locks.size() == 3);
    int seen = 0;
    for (const auto& l : locks)
    {
        if (l.slot == model::LockSlot::Attack)
            CHECK(l.value == 111.0);
        if (l.slot == model::LockSlot::LfoSpeed)
            CHECK(l.value == (l.track == 0 ? 38.5 : 64.0));
        seen += l.slot == model::LockSlot::Attack || l.slot == model::LockSlot::LfoSpeed;
    }
    CHECK(seen == 3);
    // The default SPEED 21 (0.039 Hz there) is slower than this app's slowest: the slowest, reported.
    writeBundle(dir / "D.sixteen", Value(cbor::Map {}),
                {{0, track(0, map({{tag<&model::Track::lfo>(), map({{tag<&model::Lfo::destination>(), Value("track.pan")}})}}))}});
    const auto d = open(dir / "D.sixteen", u::App::Freesp16);
    CHECK(d.project->scenes[0].tracks[0].lfo.speed == 127.0);
    CHECK(d.report.count(u::Severity::Approx) == 2); // and the stock timing's
}

TEST_CASE("universal: freesp16's effects 15–20", "[universal][fx]")
{
    const auto dir = scratch("fx");
    const auto slot = [](int type, std::initializer_list<double> params)
    {
        cbor::Array a;
        for (const double p : params)
            a.emplace_back(p);
        return map({{tag<&model::EffectSlot::type>(), Value(type)}, {tag<&model::EffectSlot::params>(), Value(std::move(a))}});
    };
    const auto lock = [](int unit, int knob, double v)
    {
        return map({{tag<&model::StepLock::step>(), Value(0)},
                    {tag<&model::StepLock::track>(), Value(0)},
                    {tag<&model::StepLock::slot>(), Value(static_cast<int>(model::fxLockSlot(unit, knob)))},
                    {tag<&model::StepLock::value>(), Value(v)}});
    };
    const auto ofType = [](const model::Pattern& p, model::LockSlot s)
    { return std::find_if(p.locks.begin(), p.locks.end(), [&](const model::StepLock& l) { return l.slot == s; }); };

    // FX1 LIMITER (GAIN 4.5 dB, CEILING −0.3 dB, RELEASE 63 ms, LINK 100 %, CLIP 0), FX2 STEREO IMAGER, FX3 PING PONG;
    // SEND FREQ SHIFTER, MASTER TRANSIENT SHAPER; track 2 RESONATOR.
    const auto inserts = map({{0, slot(15, {9.0 / 48, 117.0 / 120, 0.6, 1.0, 0.0, 0.0})},
                              {1, slot(16, {0.25, 0.5, 0.75, 0, 0, 0})},
                              {2, slot(20, {0.1, 0.2, 0.3, 0.4, 0.5, 0.6})}});
    auto scene = map({{tag<&model::Scene::tracks>(),
                       map({{0, map({{tag<&model::Track::insertFx>(), inserts}})},
                            {1, map({{tag<&model::Track::insertFx>(), map({{0, slot(19, {0.3, 0.3, 0.3, 0.3, 0.3, 0.3})}})}})}})}});
    scene.set(tag<&model::Scene::sendFx>(), slot(18, {0.6, 0.4, 0, 0, 0, 0}));
    scene.set(tag<&model::Scene::masterFx>(), slot(17, {0.75, 0.5, 0.69, 0.75, 0.5, 0.8}));
    scene = withPattern(std::move(scene), 0,
                        map({{tag<&model::Pattern::locks>(),
                              Value(cbor::Array {lock(0, 2, 0.6), lock(0, 3, 0.5), lock(1, 0, 0.2)})}}));
    writeBundle(dir / "X.sixteen", Value(cbor::Map {}), {{0, scene}});
    const auto o = open(dir / "X.sixteen", u::App::Freesp16);
    const auto& s = o.project->scenes[0];

    const auto& lim = s.tracks[0].insertFx[0];
    CHECK(lim.type == model::EffectType::Limiter);
    CHECK(lim.params[0] == Catch::Approx(9.0 / 48)); // the same fraction plays the same 4.5 dB
    CHECK(lim.params[1] == Catch::Approx(117.0 / 120));
    CHECK(lim.params[2] == Catch::Approx((63.0 - 5) / 995)); // 10^(0.03·60) = 63 ms
    CHECK(lim.params[3] == 0.0);
    CHECK(noted(o.report, u::Severity::Info, "whole dB"));
    CHECK_FALSE(noted(o.report, u::Severity::Lost, "LINK"));

    // Their STEREO IMAGER, FREQ SHIFTER, RESONATOR and PING PONG are this app's ports: every knob kept.
    const auto& imager = s.tracks[0].insertFx[1];
    CHECK(imager.type == model::EffectType::StereoImager);
    CHECK(imager.params[0] == 0.25);
    CHECK(imager.params[2] == 0.75);
    CHECK(s.tracks[0].insertFx[2].type == model::EffectType::PingPong);
    CHECK(s.tracks[0].insertFx[2].params[5] == 0.6);
    CHECK(s.tracks[1].insertFx[0].type == model::EffectType::Resonator);
    CHECK(s.sendFx.type == model::EffectType::FreqShifter);
    CHECK(s.sendFx.params[0] == 0.6);

    const auto& tr = s.masterFx;
    CHECK(tr.type == model::EffectType::Transient);
    CHECK(tr.params[2] == Catch::Approx(0.30)); // TIME 50^0.69 ≈ 14.9 ms → SPEED log10(30/14.9)
    CHECK(tr.params[3] == Catch::Approx(0.7));  // +6 dB
    CHECK(tr.params[4] == 0.0);
    CHECK(tr.params[5] == Catch::Approx(0.8));  // MIX
    CHECK(tr.type1 == 1);                        // CLIP 50 %: ON

    // RELEASE converted, LINK dropped, the imager's kept.
    const auto& pattern = s.patterns[0];
    CHECK(pattern.locks.size() == 2);
    const auto release = ofType(pattern, model::fxLockSlot(0, 2));
    REQUIRE(release != pattern.locks.end());
    CHECK(release->value == Catch::Approx((63.0 - 5) / 995));
    CHECK(ofType(pattern, model::fxLockSlot(0, 3)) == pattern.locks.end());
    const auto width = ofType(pattern, model::fxLockSlot(1, 0));
    REQUIRE(width != pattern.locks.end());
    CHECK(width->value == 0.2);
    CHECK(o.report.count(u::Severity::Lost) == 1); // the LINK lock

    // Beyond this app's ranges: their RELEASE 1 ms is 5 ms here, TIME 50 ms is SPEED's slowest (30 ms); a lock that far
    // plays the end too, noted.
    // Track 0's LFO moves LINK, which this app has not: dropped.
    auto far = map({{tag<&model::Scene::tracks>(),
                     map({{0, map({{tag<&model::Track::insertFx>(), map({{0, slot(15, {0, 1, 0, 1, 0, 0})}})},
                                   {tag<&model::Track::lfo>(), map({{tag<&model::Lfo::destination>(), Value("fx1.p4")},
                                                                    {tag<&model::Lfo::destination2>(), Value("fx1.p3")},
                                                                    {tag<&model::Lfo::envelopeDestination>(),
                                                                     Value("fx1.p4")}})}})}})}});
    far.set(tag<&model::Scene::masterFx>(), slot(17, {0.5, 0.5, 1.0, 0.5, 0, 1}));
    far = withPattern(std::move(far), 0, map({{tag<&model::Pattern::locks>(), Value(cbor::Array {lock(0, 2, 0.0)})}}));
    writeBundle(dir / "Y.sixteen", Value(cbor::Map {}), {{0, far}});
    const auto y = open(dir / "Y.sixteen", u::App::Freesp16);
    CHECK(y.project->scenes[0].tracks[0].insertFx[0].params[2] == 0.0);
    CHECK(y.project->scenes[0].masterFx.params[2] == 0.0);
    CHECK(noted(y.report, u::Severity::Approx, "RELEASE 1.0 ms is 5 ms"));
    CHECK(noted(y.report, u::Severity::Approx, "TIME 50 ms plays as SPEED 30 ms"));
    CHECK(noted(y.report, u::Severity::Approx, "1 step locks or motion points"));
    CHECK(y.project->scenes[0].tracks[0].lfo.destination.empty());
    CHECK(y.project->scenes[0].tracks[0].lfo.envelopeDestination.empty()); // every modulation route, not DEST alone
    CHECK(y.project->scenes[0].tracks[0].lfo.destination2 == "fx1.p3");
    CHECK(noted(y.report, u::Severity::Lost, "a modulation moved fx1.p4"));
    CHECK(noted(y.report, u::Severity::Approx, "a modulation moves fx1.p3"));

    // A chunk either app may have saved that also shows this app's members: 15 may be this app's RING MOD that
    // LiveSP16 kept unread, so it stays, noted.
    auto mixed = track(0, map({{tag<&model::Track::insertFx>(), map({{0, slot(15, {0.5, 0, 0, 0, 0, 0})}})},
                               {tag<&model::Track::midiScale>(), map({{4, Value(-3)}})}}));
    mixed.set(tag<&model::Scene::stockEnvelopeTiming>(), Value(true));
    writeBundle(dir / "W.sixteen", Value(cbor::Map {}), {{0, mixed}});
    const auto w = open(dir / "W.sixteen");
    CHECK(w.report.source == u::App::Freesp16Family);
    CHECK(w.project->scenes[0].tracks[0].insertFx[0].type == model::EffectType::RingMod);
    CHECK(noted(w.report, u::Severity::Approx, "in freesp16 it would be LIMITER"));
}

TEST_CASE("universal: OPEN of a bundle in freesp16's folder", "[universal][import]")
{
    const auto root = scratch("import");
    const auto data = root / "freesp16-data" / "freesp16";
    const auto source = data / "Projects" / "Song.sixteen";
    fs::create_directories(data / "Samples");
    std::ofstream(data / "Samples" / "k.wav") << "RIFF";
    const auto samples = map({{tag<&model::Project::samples>(),
                               Value(cbor::Array {map({{tag<&model::SampleRef::id>(), Value("sha256:aa")},
                                                       {tag<&model::SampleRef::path>(), Value("$Lib/Samples/k.wav")},
                                                       {tag<&model::SampleRef::name>(), Value("k")}}),
                                                  map({{tag<&model::SampleRef::id>(), Value("sha256:bb")},
                                                       {tag<&model::SampleRef::path>(), Value("$Lib/Samples/gone.wav")}})})}});
    writeBundle(source, samples, {{0, track(0, padScale(kIonian, 0, -16))}});
    const auto before = readText(source / "manifest.cbor");
    // A link in the bundle to a folder outside it: never followed, so nothing of that folder is copied.
    fs::create_directories(root / "outside");
    std::ofstream(root / "outside" / "secret.txt") << "x";
    fs::create_directory_symlink(root / "outside", source / "linked");
    // The bundle's other files come along as independent copies; a file that is a link is left out, never read.
    fs::create_directories(source / "samples");
    std::ofstream(source / "samples" / "rec.wav") << "RIFFrec";
    fs::create_symlink(root / "outside" / "secret.txt", source / "samples" / "link.wav");
    fs::create_directories(source / "plugins");
    std::ofstream(source / "plugins" / "state.bin") << "state";
    // What the other app's own save left beside its bundle (an interrupted save): never recovered, nor removed, here.
    const auto theirStaging = source.parent_path() / "Song.sixteen.tmp-1-0badf00d";
    fs::create_directories(theirStaging);
    std::ofstream(theirStaging / "manifest.cbor") << "x";

    const std::array roots {root};
    const auto own = root / "driftos" / "Projects";
    const auto listed = u::otherAppProjects(roots, own);
    REQUIRE(listed.size() == 1);
    CHECK(listed[0].name == "Song");
    CHECK(listed[0].app == u::App::Freesp16);
    CHECK(u::appOfFolder(source) == u::App::Freesp16);
    CHECK_FALSE(u::appOfFolder(own / "Song.sixteen").has_value());

    services::library::SampleRoots ours;
    ours.library = root / "driftos";
    const auto dest = own / "Song.sixteen";
    auto r = u::importBundle(source, dest, {.roots = ours});
    if (! r)
        FAIL(r.error().message + " / " + r.error().detail);
    CHECK(r.value().source == u::App::Freesp16);
    CHECK(readText(source / "manifest.cbor") == before); // the original is never written
    for (const auto& e : manifestEntries(dest))
        CHECK(store::writtenByThisApp(e));
    CHECK(fs::is_regular_file(dest / u::kReportFile));
    CHECK(readText(dest / u::kReportFile).find("SAMPLES: not found") != std::string::npos);
    int secrets = 0;
    for (const auto& e : fs::recursive_directory_iterator(dest))
        secrets += e.path().filename() == "secret.txt";
    CHECK(secrets == 0);
    CHECK(noted(r.value(), u::Severity::Lost, "a link in the original was not copied: linked"));
    CHECK(noted(r.value(), u::Severity::Lost, "a link in the original was not copied: samples/link.wav"));
    CHECK_FALSE(fs::exists(fs::symlink_status(dest / "samples" / "link.wav")));
    CHECK(readText(dest / "samples" / "rec.wav") == "RIFFrec");
    CHECK(readText(dest / "plugins" / "state.bin") == "state");
    CHECK(fs::hard_link_count(dest / "samples" / "rec.wav") == 1); // a copy: an edit here never reaches the original
    CHECK(fs::hard_link_count(source / "samples" / "rec.wav") == 1);
    CHECK(fs::exists(theirStaging / "manifest.cbor"));

    auto again = store::openBundle(dest);
    REQUIRE(again);
    const auto& p = *again.value().project;
    CHECK(p.scenes[0].tracks[0].padScale.windowOffset == -1);
    CHECK(p.samples[0].path == (data / "Samples" / "k.wav").string()); // where it is (no root of ours holds it)
    CHECK(p.samples[1].path == "$Lib/Samples/gone.wav");
    // Opened again without a hint, the copy reads as this app's: every chunk carries the mark.
    CHECK_FALSE(open(dest).report.converted());
    CHECK_FALSE(u::importBundle(source, dest).ok()); // never over a project

    const auto leftovers = [&]
    {
        int n = 0;
        for (const auto& e : fs::directory_iterator(own))
            n += e.path().filename().string().find(".tmp-") != std::string::npos;
        return n;
    };
    CHECK(leftovers() == 0);

    // What the open could not read in the original is in the report as LOST; the original stays as it was.
    const auto damaged = data / "Projects" / "Damaged.sixteen";
    writeBundle(damaged, Value(cbor::Map {}), {{2, track(0, padScale(kIonian, 0, -16))}});
    const auto chunk = damaged / store::sceneChunkName(2);
    const auto size = fs::file_size(chunk);
    writeBytes(chunk, cbor::Bytes(size, std::byte {0xff}));
    const auto d = u::importBundle(damaged, own / "Damaged.sixteen");
    REQUIRE(d);
    CHECK(noted(d.value(), u::Severity::Lost, "in the original"));
    CHECK(fs::file_size(chunk) == size);
    // A part whose checksum does not match but which still reads may be off: APPROX, not LOST.
    const auto changed = data / "Projects" / "Changed.sixteen";
    writeBundle(changed, Value(cbor::Map {}), {});
    const auto altered = cbor::encode(map({{tag<&model::Scene::name>(), Value("Recovered")}}));
    writeBytes(changed / store::sceneChunkName(3), altered);
    const auto changedBytes = readText(changed / store::sceneChunkName(3));
    const auto c = u::importBundle(changed, own / "Changed.sixteen");
    REQUIRE(c);
    CHECK(noted(c.value(), u::Severity::Approx, "does not match its checksum"));
    CHECK_FALSE(noted(c.value(), u::Severity::Lost, "in the original"));
    const auto recovered = store::openBundle(own / "Changed.sixteen");
    REQUIRE(recovered);
    CHECK(recovered->project->scenes[3].name == "Recovered");
    CHECK(recovered->report.damaged == 0);
    CHECK(readText(changed / store::sceneChunkName(3)) == changedBytes);

    // A failed import leaves no project and no staging folder.
    fs::create_directories(data / "Projects" / "Broken.sixteen");
    writeBytes(data / "Projects" / "Broken.sixteen" / "manifest.cbor", cbor::Bytes(8, std::byte {0x00}));
    CHECK_FALSE(u::importBundle(data / "Projects" / "Broken.sixteen", own / "Broken.sixteen").ok());
    CHECK_FALSE(fs::exists(own / "Broken.sixteen"));
    CHECK(leftovers() == 0);

    // A bundle that is a link is not listed and not imported (here to one no listed folder holds); neither is one whose
    // manifest or chunk is a link.
    const auto elsewhere = root / "elsewhere" / "Far.sixteen";
    writeBundle(elsewhere, Value(cbor::Map {}), {});
    fs::create_directory_symlink(elsewhere, data / "Projects" / "Alias.sixteen");
    CHECK(u::otherAppProjects(roots, own).size() == 4); // Song, Damaged, Changed, Broken
    CHECK_FALSE(u::importBundle(data / "Projects" / "Alias.sixteen", own / "Alias.sixteen").ok());
    const auto linkedManifest = data / "Projects" / "LinkedManifest.sixteen";
    writeBundle(linkedManifest, Value(cbor::Map {}), {});
    fs::rename(linkedManifest / "manifest.cbor", root / "outside" / "manifest.cbor");
    fs::create_symlink(root / "outside" / "manifest.cbor", linkedManifest / "manifest.cbor");
    const auto noManifest = u::importBundle(linkedManifest, own / "LinkedManifest.sixteen");
    REQUIRE_FALSE(noManifest.ok());
    CHECK(noManifest.error().message.starts_with("Not a project"));
    CHECK_FALSE(fs::exists(own / "LinkedManifest.sixteen"));
    // A link with a chunk's name in any case (a FAT stick finds scene-01.cbor as SCENE-01.CBOR).
    const auto upper = data / "Projects" / "LinkedUpper.sixteen";
    writeBundle(upper, Value(cbor::Map {}), {});
    fs::create_symlink(dest / store::sceneChunkName(0), upper / "SCENE-99.CBOR");
    CHECK_FALSE(u::importBundle(upper, own / "LinkedUpper.sixteen").ok());
    const auto linkedChunk = data / "Projects" / "LinkedChunk.sixteen";
    writeBundle(linkedChunk, Value(cbor::Map {}), {});
    fs::remove(linkedChunk / store::sceneChunkName(0));
    fs::create_symlink(dest / store::sceneChunkName(0), linkedChunk / store::sceneChunkName(0));
    const auto refused = u::importBundle(linkedChunk, own / "LinkedChunk.sixteen");
    REQUIRE_FALSE(refused.ok());
    CHECK(refused.error().detail.find("is a link") != std::string::npos);
    CHECK_FALSE(fs::exists(own / "LinkedChunk.sixteen"));
    CHECK(leftovers() == 0);

    // A file of the original that cannot be read fails the import during its save: nothing is left in Projects. (Not
    // where the test runs with rights that read it anyway.)
    const auto locked = data / "Projects" / "Locked.sixteen";
    writeBundle(locked, Value(cbor::Map {}), {});
    fs::create_directories(locked / "samples");
    std::ofstream(locked / "samples" / "a.wav") << "RIFF";
    fs::permissions(locked / "samples" / "a.wav", fs::perms::none);
    if (! std::ifstream(locked / "samples" / "a.wav"))
    {
        CHECK_FALSE(u::importBundle(locked, own / "Locked.sixteen").ok());
        CHECK_FALSE(fs::exists(own / "Locked.sixteen"));
        CHECK(leftovers() == 0);
    }
    fs::permissions(locked / "samples" / "a.wav", fs::perms::owner_all);
}

TEST_CASE("universal: another app's stock import gets the unit's VOLUME and SEND AMOUNT locks", "[universal][mixer]")
{
    // freesp16 and LiveSP16 read a stock file's word 13 as SEND AMOUNT and 15 as VOLUME and stamp importer 3 (their
    // pins): the store reads such a project's locks as the unit does, as it does this app's own older imports. Scene 1:
    // a lock of each on the tracks the importer reads with its SAMPLE table (SAMPLE, PLUGIN, THRU: trade places) and on
    // MIDI and AS-1 tracks (other tables: stay); scene 2: a SAMPLE lock in a scene this app saved as the unit's reading
    // (Scene::stockMixerLocks).
    using enum model::LockSlot;
    const auto root = scratch("mixer");
    const auto folder = root / "freesp16-data" / "freesp16" / "Projects";
    const auto own = root / "own";
    fs::create_directories(own);
    const auto imported = [](int importer)
    {
        return map({{tag<&model::Project::origin>(),
                     map({{tag<&model::ProjectOrigin::format>(), Value("sp16-prj")},
                          {tag<&model::ProjectOrigin::importer>(), Value(importer)}})}});
    };
    const auto stock = imported(3);
    const auto lock = [](int track, model::LockSlot slot = SendAmount)
    {
        return map({{tag<&model::StepLock::step>(), Value(1)},
                    {tag<&model::StepLock::track>(), Value(track)},
                    {tag<&model::StepLock::slot>(), Value(static_cast<int>(slot))},
                    {tag<&model::StepLock::value>(), Value(40.0)}});
    };
    const auto locks = [](cbor::Array l) { return map({{tag<&model::Pattern::locks>(), Value(std::move(l))}}); };
    const auto kind = [](model::TrackType t)
    { return map({{tag<&model::Track::type>(), Value(static_cast<int>(t))}}); };
    const auto scene = withPattern(map({{tag<&model::Scene::tracks>(),
                                         map({{1, kind(model::TrackType::Midi)},
                                              {3, kind(model::TrackType::As1)},
                                              {4, kind(model::TrackType::Plugin)},
                                              {5, kind(model::TrackType::Thru)}})}}),
                                   0,
                                   locks(cbor::Array {lock(0), lock(1), lock(2, Volume), lock(3), lock(4),
                                                      lock(5, Volume)}));
    auto marked = withPattern(Value(cbor::Map {}), 0, locks(cbor::Array {lock(0)}));
    marked.set(tag<&model::Scene::stockMixerLocks>(), Value(true));
    const auto slotOf = [](const model::Scene& s, int track)
    {
        const auto& l = s.patterns[0].locks;
        const auto it = std::find_if(l.begin(), l.end(), [&](const model::StepLock& x) { return x.track == track; });
        REQUIRE(it != l.end());
        return it->slot;
    };

    writeBundle(folder / "V.sixteen", stock, {{0, scene}, {1, marked}});
    auto r = u::importBundle(folder / "V.sixteen", own / "V.sixteen");
    REQUIRE(r);
    const std::string note = "VOLUME and SEND AMOUNT step locks trade places in 1 scene, as the unit plays the stock "
                             "project it was imported from (its importer, version 3, read them the other way round; a "
                             "lock added by hand moves too)";
    CHECK(noted(r.value(), u::Severity::Info, note));
    // The saved copy holds the unit's reading and says so: this app opens it as it is, again and again.
    for (int pass = 0; pass < 2; ++pass)
    {
        auto again = store::openBundle(own / "V.sixteen");
        REQUIRE(again);
        const auto& p = *again.value().project;
        CHECK(slotOf(p.scenes[0], 0) == Volume);
        CHECK(slotOf(p.scenes[0], 1) == SendAmount); // MIDI
        CHECK(slotOf(p.scenes[0], 2) == SendAmount);
        CHECK(slotOf(p.scenes[0], 3) == SendAmount); // AS-1
        CHECK(slotOf(p.scenes[0], 4) == Volume);     // PLUGIN
        CHECK(slotOf(p.scenes[0], 5) == SendAmount); // THRU
        CHECK(slotOf(p.scenes[1], 0) == SendAmount); // already the unit's
        if (pass == 0)
            REQUIRE(store::saveBundle(p, own / "V.sixteen"));
    }

    // LiveSP16's imports the same.
    const auto live = root / "livesp16-data" / "livesp16" / "Projects";
    writeBundle(live / "V.sixteen", stock, {{0, scene}});
    auto l = u::importBundle(live / "V.sixteen", own / "VL.sixteen");
    REQUIRE(l);
    CHECK(l.value().source == u::App::LiveSp16);
    CHECK(noted(l.value(), u::Severity::Info, note));
    auto lo = store::openBundle(own / "VL.sixteen");
    REQUIRE(lo);
    CHECK(slotOf(lo.value().project->scenes[0], 0) == Volume);

    // Not a stock import, or one by an importer that reads them as the unit does: the locks stay where the other app
    // put them, with no note.
    for (const auto& [name, project] : {std::pair {"W", Value(cbor::Map {})}, std::pair {"X", imported(12)}})
    {
        writeBundle(folder / (std::string(name) + ".sixteen"), project, {{0, scene}});
        auto w = u::importBundle(folder / (std::string(name) + ".sixteen"), own / (std::string(name) + ".sixteen"));
        REQUIRE(w);
        CHECK_FALSE(noted(w.value(), u::Severity::Info, "VOLUME and SEND AMOUNT"));
        auto wo = store::openBundle(own / (std::string(name) + ".sixteen"));
        REQUIRE(wo);
        CHECK(slotOf(wo.value().project->scenes[0], 0) == SendAmount);
        CHECK(slotOf(wo.value().project->scenes[0], 2) == Volume);
    }

    // The scene member only this app writes (tag 16) says this app saved the part at some point.
    auto ours = Value(cbor::Map {});
    ours.set(tag<&model::Scene::stockMixerLocks>(), Value(true));
    writeBundle(folder / "K.sixteen", Value(cbor::Map {}), {{0, ours}});
    CHECK(noted(open(folder / "K.sixteen", u::App::Freesp16).report, u::Severity::Info,
                "kept settings this app had saved before freesp16"));
    writeBundle(folder / "L.sixteen", Value(cbor::Map {}), {{0, Value(cbor::Map {})}});
    CHECK_FALSE(noted(open(folder / "L.sixteen", u::App::Freesp16).report, u::Severity::Info,
                      "kept settings this app had saved before freesp16"));
}

TEST_CASE("universal: another app's OFFSET counts 1/48 step here", "[universal][offset]")
{
    // freesp16 and LiveSP16 count OFFSET in 1/24 step (their pins): the store doubles a scene saved without
    // Scene::stockOffsets, as it does this app's own older scenes, and a whole step (±24) becomes ±47. Track 0: OFFSET 12,
    // an OFFSET lock of 24, a cell of −6 and a motion lane through −24; track 1: OFFSET −24. Scene 2 was saved by this
    // app in 1/48 step (Scene::stockOffsets): OFFSET 20 and a lock of 30 stay as they are, and count for no note.
    const auto root = scratch("offset");
    const auto folder = root / "freesp16-data" / "freesp16" / "Projects";
    const auto own = root / "own";
    fs::create_directories(own);
    const auto seq = [](int offset)
    { return map({{tag<&model::Track::seq>(), map({{tag<&model::SequencerSettings::offset>(), Value(offset)}})}}); };
    auto first = seq(12);
    first.set(tag<&model::Track::motion>(),
              Value(cbor::Array {map({{tag<&model::MotionLane::param>(), Value("seq.offset")},
                                      {tag<&model::MotionLane::points>(),
                                       Value(cbor::Array {map({{tag<&model::MotionPoint::value>(), Value(-24.0)}}),
                                                          map({{tag<&model::MotionPoint::position>(), Value(4.0)},
                                                               {tag<&model::MotionPoint::value>(), Value(6.0)}})})}})}));
    auto cell = map({{tag<&model::StepCell::trig>(), Value(1)}, {tag<&model::StepCell::offset>(), Value(-6)}});
    const auto pattern =
        map({{tag<&model::Pattern::locks>(),
              Value(cbor::Array {map({{tag<&model::StepLock::step>(), Value(1)},
                                      {tag<&model::StepLock::track>(), Value(0)},
                                      {tag<&model::StepLock::slot>(), Value(static_cast<int>(model::LockSlot::Offset))},
                                      {tag<&model::StepLock::value>(), Value(24.0)}})})},
             {tag<&model::Pattern::cells>(), map({{0, map({{0, cell}})}})}}); // track 0, step 1
    const auto scene =
        withPattern(map({{tag<&model::Scene::tracks>(), map({{0, std::move(first)}, {1, seq(-24)}})}}), 0, pattern);
    auto marked = withPattern(track(0, seq(20)), 0,
                              map({{tag<&model::Pattern::locks>(),
                                    Value(cbor::Array {map({{tag<&model::StepLock::step>(), Value(1)},
                                                            {tag<&model::StepLock::track>(), Value(0)},
                                                            {tag<&model::StepLock::slot>(),
                                                             Value(static_cast<int>(model::LockSlot::Offset))},
                                                            {tag<&model::StepLock::value>(), Value(30.0)}})})}}));
    marked.set(tag<&model::Scene::stockOffsets>(), Value(true));
    writeBundle(folder / "O.sixteen", Value(cbor::Map {}), {{0, scene}, {1, marked}});
    auto r = u::importBundle(folder / "O.sixteen", own / "O.sixteen");
    REQUIRE(r);
    CHECK(noted(r.value(), u::Severity::Approx,
                "OFFSET: 3 values of a whole step (±24 in 1/24 step) are ±47 in 1/48 step here"));
    // The copy says it counts 1/48 step: this app opens it as it is, again and again.
    for (int pass = 0; pass < 2; ++pass)
    {
        auto again = store::openBundle(own / "O.sixteen");
        REQUIRE(again);
        const auto& s = again.value().project->scenes[0];
        CHECK(s.tracks[0].seq.offset == 24);
        CHECK(s.tracks[1].seq.offset == -47);
        REQUIRE(s.patterns[0].locks.size() == 1);
        CHECK(s.patterns[0].locks[0].value == 47.0);
        CHECK(s.patterns[0].cells[0][0].offset == -12);
        REQUIRE(s.tracks[0].motion.size() == 1);
        REQUIRE(s.tracks[0].motion[0].points.size() == 2);
        CHECK(s.tracks[0].motion[0].points[0].value == -47.0);
        CHECK(s.tracks[0].motion[0].points[1].value == 12.0);
        const auto& m = again.value().project->scenes[1];
        CHECK(m.tracks[0].seq.offset == 20);
        REQUIRE(m.patterns[0].locks.size() == 1);
        CHECK(m.patterns[0].locks[0].value == 30.0);
        if (pass == 0)
            REQUIRE(store::saveBundle(*again.value().project, own / "O.sixteen"));
    }

    // No whole step: no note.
    writeBundle(folder / "P.sixteen", Value(cbor::Map {}), {{0, track(0, seq(12))}});
    auto p = u::importBundle(folder / "P.sixteen", own / "P.sixteen");
    REQUIRE(p);
    CHECK_FALSE(noted(p.value(), u::Severity::Approx, "OFFSET"));

    // The scene member only this app writes (tag 17) says this app saved the part at some point.
    auto ours = Value(cbor::Map {});
    ours.set(tag<&model::Scene::stockOffsets>(), Value(true));
    writeBundle(folder / "Q.sixteen", Value(cbor::Map {}), {{0, ours}});
    CHECK(noted(open(folder / "Q.sixteen", u::App::Freesp16).report, u::Severity::Info,
                "kept settings this app had saved before freesp16"));
}

TEST_CASE("universal: another app's SWING shows as the unit's %", "[universal][swing]")
{
    // freesp16 and LiveSP16 count SWING in % of a step (their pins: every second step late by swing / 100 of a step);
    // this app counts the unit's % (swing / 300): the store shows three times the number, the same timing. Their stock
    // imports hold the stock file's own number (their importers read it as it is) and keep it.
    const auto root = scratch("swing");
    const auto folder = root / "freesp16-data" / "freesp16" / "Projects";
    const auto own = root / "own";
    fs::create_directories(own);
    const auto project = [](int swing, std::optional<int> importer)
    {
        auto v = map({{tag<&model::Project::settings>(), map({{tag<&model::ProjectSettings::swing>(), Value(swing)}})}});
        if (importer)
            v.set(tag<&model::Project::origin>(), map({{tag<&model::ProjectOrigin::format>(), Value("sp16-prj")},
                                                       {tag<&model::ProjectOrigin::importer>(), Value(*importer)}}));
        return v;
    };
    writeBundle(folder / "S.sixteen", project(20, std::nullopt), {{0, Value(cbor::Map {})}});
    auto r = u::importBundle(folder / "S.sixteen", own / "S.sixteen");
    REQUIRE(r);
    CHECK(noted(r.value(), u::Severity::Info, "SWING 20 % of a step shows as 60 %"));
    for (int pass = 0; pass < 2; ++pass)
    {
        auto again = store::openBundle(own / "S.sixteen");
        REQUIRE(again);
        CHECK(again.value().project->settings.swing == 60);
        if (pass == 0)
            REQUIRE(store::saveBundle(*again.value().project, own / "S.sixteen"));
    }

    writeBundle(folder / "T.sixteen", project(52, 3), {{0, Value(cbor::Map {})}});
    auto stock = u::importBundle(folder / "T.sixteen", own / "T.sixteen");
    REQUIRE(stock);
    CHECK_FALSE(noted(stock.value(), u::Severity::Info, "SWING"));
    CHECK(store::openBundle(own / "T.sixteen").value().project->settings.swing == 52);

    // The project member only this app writes (ProjectSettings::stockSwing) says this app saved it at some point.
    auto ours = project(60, std::nullopt);
    for (auto& [key, settings] : ours.map())
        settings.set(tag<&model::ProjectSettings::stockSwing>(), Value(true));
    writeBundle(folder / "U.sixteen", ours, {{0, Value(cbor::Map {})}});
    CHECK(noted(open(folder / "U.sixteen", u::App::Freesp16).report, u::Severity::Info,
                "kept settings this app had saved before freesp16"));
}

TEST_CASE("universal: 2000 MODE in a project's settings says this app saved it", "[universal][mode2000]")
{
    // ProjectSettings::mode2000 is a member only this app writes, as masterKey is: freesp16 kept it unread.
    const auto dir = scratch("mode2000");
    writeBundle(dir / "M.sixteen",
                map({{tag<&model::Project::settings>(), map({{tag<&model::ProjectSettings::mode2000>(), Value(true)}})}}),
                {{0, Value(cbor::Map {})}});
    const auto o = open(dir / "M.sixteen", u::App::Freesp16);
    CHECK(noted(o.report, u::Severity::Info, "kept settings this app had saved before freesp16"));
    CHECK(o.project->settings.mode2000);
}

TEST_CASE("universal: the report keeps the gravest notes and counts every note", "[universal][report]")
{
    u::Report r;
    for (std::size_t i = 0; i < u::Report::kMaxNotes; ++i)
        r.add(u::Severity::Info, "", "info");
    r.add(u::Severity::Info, "", "one more info");
    r.add(u::Severity::Lost, "T", "lost");
    CHECK(r.notes.size() == u::Report::kMaxNotes);
    CHECK(r.count(u::Severity::Info) == static_cast<int>(u::Report::kMaxNotes) + 1);
    CHECK(r.count(u::Severity::Lost) == 1);
    CHECK(r.dropped == 2);
    CHECK(noted(r, u::Severity::Lost, "lost"));
    CHECK(r.text().find("1 lost, 0 approximate, 401 kept differently") != std::string::npos);
    CHECK(r.text().find("(2 more notes not listed)") != std::string::npos);

    // Merged: the other report's unlisted notes are counted too.
    u::Report a, b;
    b.add(u::Severity::Approx, "", "approx");
    b.counts[static_cast<std::size_t>(u::Severity::Approx)] += 3; // three it could not list
    b.dropped = 3;
    a.merge(b);
    CHECK(a.count(u::Severity::Approx) == 4);
    CHECK(a.notes.size() == 1);
    CHECK(a.dropped == 3);
    // Nothing converted, notes still listed (an import's LOST notes about the original).
    a.add(u::Severity::Lost, "", "in the original, x");
    CHECK(a.text().find("in the original, x") != std::string::npos);
}
