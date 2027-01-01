// Sample pool, worker loads and the per-track slots (LIB-012/030/031; ported from v1 tests/unit/library/test_pool.cpp):
// the same file on 16 tracks is resident once, concurrent requests share one decode, editing a file on disk reloads
// it on every track, the memory limit refuses, references are counted and nothing is freed while referenced; cancel,
// progress, supersede, missing files, stock sidecars; worker loads end to end through the completion queue.
#include "LibraryTestAudio.h"

#include "services/interop/sp16/ValueTreeCodec.h"
#include "services/library/Decoder.h"
#include "services/library/TrackSamples.h"
#include "services/library/Workers.h"
#include "services/store/AtomicWriter.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace services::library;
using base::SceneIndex;
using base::TrackIndex;
namespace fs = std::filesystem;

namespace
{
// Writes a generated sample (mono 16-bit sine unless told otherwise) and returns the file.
fs::path writeSample(const fs::path& file, std::int64_t frames = 4410, double hz = 440, int channels = 1,
                     double rate = 44100)
{
    libtest::Spec s;
    s.channels = channels;
    s.rate = rate;
    std::vector<std::vector<float>> src;
    for (int c = 0; c < channels; ++c)
        src.push_back(libtest::sine(frames, hz * (c + 1), rate));
    REQUIRE(libtest::writeFile(file, libtest::encode(s, src)));
    return file;
}

// The engine side as EngineBridge::installSample treats it: one reference per installed slot, the replaced one given
// back.
struct FakeEngine
{
    ~FakeEngine()
    {
        for (auto& [k, b] : slots)
            dsp::release(b);
    }
    void install(SceneIndex s, TrackIndex t, const dsp::SampleBuffer* b)
    {
        dsp::retain(b);
        auto& slot = slots[s.value() * base::kTracks + t.value()];
        dsp::release(std::exchange(slot, b));
        ++installs;
    }
    const dsp::SampleBuffer* at(int s, int t) const
    {
        const auto it = slots.find(s * base::kTracks + t);
        return it == slots.end() ? nullptr : it->second;
    }
    std::map<int, const dsp::SampleBuffer*> slots;
    int installs = 0;
};

struct Fixture
{
    explicit Fixture(SamplePool::Config config = {}) : pool(workers, config), tracks(pool, roots())
    {
        tracks.onInstalled = [this](SceneIndex s, TrackIndex t, const dsp::SampleBuffer* b) { engine.install(s, t, b); };
        pool.onReplaced = [this](const dsp::SampleBuffer* a, const dsp::SampleBuffer* b) { tracks.replace(a, b); };
    }
    ~Fixture()
    {
        workers.drain();
        tracks.clearAll();
    }
    SampleRoots roots() const
    {
        SampleRoots r;
        r.library = tmp.dir() / "Lib";
        r.bundle = tmp.dir() / "Song.sixteen";
        r.externals["INTERNAL"] = tmp.dir() / "emmc";
        return r;
    }
    fs::path samples() const { return tmp.dir() / "Lib" / "Samples"; }

    libtest::TempDir tmp {"pool"};
    Workers workers {2};
    FakeEngine engine; // destroyed after the slots and before the pool
    SamplePool pool;
    TrackSamples tracks;
};

SceneIndex sc(int s) { return SceneIndex {s}; }
TrackIndex tr(int t) { return TrackIndex {t}; }

std::unique_ptr<model::Project> projectWith(const std::vector<std::pair<int, model::SampleRef>>& tracks)
{
    auto p = model::newProject();
    for (const auto& [t, ref] : tracks)
    {
        if (p->sample(ref.id) == nullptr)
            p->samples.push_back(ref);
        p->scenes[0].tracks[static_cast<std::size_t>(t)].playback.sample = ref.id;
    }
    return p;
}
} // namespace

TEST_CASE("lib.pool: USB activity follows worker reads under the exact mount and skips cache hits", "[library][pool]")
{
    Fixture f;
    const auto mount = f.tmp.dir() / "sda10";
    const auto file = writeSample(mount / "Samples" / "kick.wav");
    const auto load = [&] {
        f.pool.request({file, 44100}, [](base::Result<SampleHandle> result, const LoadInfo&) { REQUIRE(result.ok()); });
    };
    load();
    CHECK(f.pool.loadingFrom(mount.string()));
    CHECK(f.pool.loadingFrom(mount.string() + "/"));
    CHECK_FALSE(f.pool.loadingFrom((f.tmp.dir() / "sda1").string()));
    CHECK_FALSE(f.pool.loadingFrom(""));
    f.workers.drain();
    CHECK_FALSE(f.pool.loadingFrom(mount.string()));
    load();
    CHECK(f.pool.pendingCount() == 1);
    CHECK_FALSE(f.pool.loadingFrom(mount.string()));
    f.workers.drain();
}

TEST_CASE("lib.pool: the same file on every track is resident once and installed on every slot", "[library][pool]")
{
    Fixture f;
    const auto file = writeSample(f.samples() / "kick.wav");
    model::SampleRef ref {"sha256:kick", "$Lib/Samples/kick.wav", "kick", {}};
    std::vector<std::pair<int, model::SampleRef>> all;
    for (int t = 0; t < base::kTracks; ++t)
        all.push_back({t, ref});
    auto project = projectWith(all);
    int done = 0;
    f.tracks.syncAll(*project, 44100, [&](SceneIndex, TrackIndex, base::Result<SampleHandle> r, const LoadInfo&) {
        CHECK(r.ok());
        ++done;
    });
    for (int t = 0; t < base::kTracks; ++t)
        CHECK(f.tracks.loading(sc(0), tr(t)));
    CHECK(f.pool.pendingCount() == 1); // one decode serves all of them
    f.workers.drain();
    CHECK(done == base::kTracks);
    CHECK(f.pool.bufferCount() == 1);
    const auto* buffer = f.tracks.current(sc(0), tr(0));
    REQUIRE(buffer != nullptr);
    for (int t = 0; t < base::kTracks; ++t)
    {
        CHECK(f.tracks.current(sc(0), tr(t)) == buffer);
        CHECK(f.engine.at(0, t) == buffer);
        CHECK_FALSE(f.tracks.loading(sc(0), tr(t)));
        CHECK(f.tracks.progress(sc(0), tr(t)) == 1.0f);
    }
    CHECK(buffer->refs.load() == 2u * base::kTracks); // the document's uses + the engine's slots
    CHECK(f.pool.residentBytes() == static_cast<std::int64_t>(dsp::sampleBufferBytes(buffer)));
    CHECK(f.pool.uses(file));
    CHECK(f.pool.find(file, 44100) == buffer);
    CHECK(f.pool.find(file, 48000) == nullptr);
    REQUIRE_FALSE(f.pool.overview(buffer).levels.empty());
    CHECK(f.pool.overview(buffer).levels.back().min.size() == 1);
    CHECK(f.pool.overview(buffer).levels.back().max[0] > 0.4f);

    // Syncing again changes nothing (no reload, no install).
    const int installs = f.engine.installs;
    f.tracks.syncAll(*project, 44100);
    CHECK(f.pool.pendingCount() == 0);
    CHECK(f.engine.installs == installs);

    // A second file with the same audio shares the buffer (content key).
    fs::copy_file(file, f.samples() / "kick copy.wav");
    bool shared = false;
    f.pool.request({f.samples() / "kick copy.wav", 44100}, [&](base::Result<SampleHandle> r, const LoadInfo&) {
        shared = r.ok() && r.value().get() == buffer;
    });
    f.workers.drain();
    CHECK(shared);
    CHECK(f.pool.bufferCount() == 1);
}

TEST_CASE("lib.pool: a stereo sample's channels are overviewed apart on a worker at the first ask; a mono one's are "
          "not",
          "[library][pool]")
{
    Fixture f;
    std::vector<SampleHandle> held;
    for (const int channels : {2, 1})
    {
        CAPTURE(channels);
        const auto file = writeSample(f.samples() / (channels == 2 ? "stereo.wav" : "mono.wav"), 44100, 440, channels);
        f.pool.request({file, 44100}, [&](base::Result<SampleHandle> r, const LoadInfo&) {
            REQUIRE(r.ok());
            held.push_back(std::move(r.value()));
        });
        f.workers.drain();
        REQUIRE_FALSE(held.empty());
        const auto* b = held.back().get();
        REQUIRE(b != nullptr);
        REQUIRE(b->channels == channels);
        CHECK(f.pool.channelOverview(b, 0) == nullptr); // asked: building (mono: never)
        CHECK(f.pool.channelOverview(b, 1) == nullptr);
        f.workers.drain();
        const auto* l = f.pool.channelOverview(b, 0);
        const auto* r = f.pool.channelOverview(b, 1);
        if (channels == 1)
        {
            CHECK(l == nullptr);
            CHECK(r == nullptr);
            continue;
        }
        REQUIRE(l != nullptr);
        REQUIRE(r != nullptr);
        CHECK(f.pool.channelOverview(b, 2) == nullptr);
        // Each is its own channel's, at full scale: the finest bins' peaks are that channel's samples' (L 440 Hz, R
        // 880 Hz).
        for (const auto& [o, c] : {std::pair {l, 0}, std::pair {r, 1}})
        {
            CAPTURE(c);
            REQUIRE_FALSE(o->levels.empty());
            const auto& fine = o->levels.front();
            REQUIRE_FALSE(fine.max.empty());
            const auto per = static_cast<std::int64_t>(fine.framesPerBin);
            REQUIRE(per > 1);
            int wrong = 0;
            for (std::size_t bin = 0; bin < std::min<std::size_t>(fine.max.size(), 32); ++bin)
            {
                float lo = 1.0f, hi = -1.0f;
                for (std::int64_t i = static_cast<std::int64_t>(bin) * per;
                     i < static_cast<std::int64_t>(bin + 1) * per && i < b->frames; ++i)
                {
                    lo = std::min(lo, dsp::sampleAt(*b, c, i));
                    hi = std::max(hi, dsp::sampleAt(*b, c, i));
                }
                wrong += std::abs(fine.max[bin] - hi) > 1e-4f || std::abs(fine.min[bin] - lo) > 1e-4f ? 1 : 0;
            }
            CHECK(wrong == 0);
        }
    }
}

TEST_CASE("lib.pool: requests for one file while it decodes are served by one decode", "[library][pool]")
{
    Fixture f;
    const auto file = writeSample(f.samples() / "a.wav", 44100);
    std::vector<const dsp::SampleBuffer*> got;
    std::string id;
    for (int i = 0; i < 5; ++i)
        f.pool.request({file, 44100, i == 4}, [&, i](base::Result<SampleHandle> r, const LoadInfo& info) {
            REQUIRE(r.ok());
            got.push_back(r.value().get());
            if (i == 4)
                id = info.contentId;
        });
    CHECK(f.pool.pendingCount() == 1);
    CHECK(f.pool.bufferCount() == 0); // nothing is delivered inside request()
    f.workers.drain();
    REQUIRE(got.size() == 5);
    for (const auto* h : got)
        CHECK(h == got[0]);
    CHECK(id == contentIdOfFile(file).value());
    CHECK(got[0]->refs.load() == 0); // nobody kept it: cached, not freed
    CHECK(f.pool.bufferCount() == 1);
    CHECK(f.pool.cachedBytes() == f.pool.residentBytes());

    // Cached: served without decoding, on the next pump; the hash is kept.
    bool cached = false;
    std::string again;
    f.pool.request({file, 44100, true}, [&](base::Result<SampleHandle>, const LoadInfo& info) {
        cached = info.cached;
        again = info.contentId;
    });
    CHECK_FALSE(cached);
    f.workers.drain();
    CHECK(cached);
    CHECK(again == id);

    // Another engine rate is another buffer (resampled).
    const dsp::SampleBuffer* at48 = nullptr;
    f.pool.request({file, 48000}, [&](base::Result<SampleHandle> r, const LoadInfo& info) {
        REQUIRE(r.ok());
        at48 = r.value().get();
        CHECK(info.resampled);
    });
    f.workers.drain();
    REQUIRE(at48 != nullptr);
    CHECK(at48 != got[0]);
    CHECK(at48->sampleRate == 48000);
    CHECK(at48->frames == 48000);
    CHECK(f.pool.bufferCount() == 2);
    CHECK(f.pool.purge() == 2);
    CHECK(f.pool.residentBytes() == 0);
}

TEST_CASE("lib.pool: editing a file on disk reloads it on every track", "[library][pool]")
{
    Fixture f;
    const auto file = writeSample(f.samples() / "loop.wav", 4410, 440);
    model::SampleRef ref {"sha256:loop", "$Lib/Samples/loop.wav", "loop", {}};
    auto project = projectWith({{2, ref}, {9, ref}});
    f.tracks.syncAll(*project, 44100);
    f.workers.drain();
    const auto* before = f.tracks.current(sc(0), tr(2));
    REQUIRE(before != nullptr);

    f.pool.reloadAllIfChanged(); // unchanged file: nothing happens
    f.workers.drain();
    CHECK(f.tracks.current(sc(0), tr(2)) == before);

    writeSample(file, 8820, 880); // edited (new size and content)
    fs::last_write_time(file, fs::last_write_time(file) + std::chrono::seconds(5));
    f.pool.reloadIfChanged(file);
    f.workers.drain();
    const auto* after = f.tracks.current(sc(0), tr(2));
    REQUIRE(after != nullptr);
    CHECK(after != before);
    CHECK(after->frames == 8820);
    CHECK(f.tracks.current(sc(0), tr(9)) == after);
    CHECK(f.engine.at(0, 2) == after);
    CHECK(f.engine.at(0, 9) == after);
    CHECK(before->refs.load() == 0);
    CHECK(f.pool.collect() == 1); // the replaced buffer goes at once
    CHECK(f.pool.bufferCount() == 1);
}

TEST_CASE("lib.pool: the memory limit refuses a sample; unreferenced buffers are evicted first", "[library][pool]")
{
    SamplePool::Config config;
    config.limitBytes = 150 * 1024; // room for one 1.5 s mono 16-bit sample (≈ 130 KB held as int16), not two
    config.cacheBytes = 0;
    Fixture f(config);
    const auto a = writeSample(f.samples() / "a.wav", 66150, 100);
    const auto b = writeSample(f.samples() / "b.wav", 66150, 200);
    SampleHandle held;
    f.pool.request({a, 44100}, [&](base::Result<SampleHandle> r, const LoadInfo&) {
        REQUIRE(r.ok());
        held = r.value();
    });
    f.workers.drain();
    std::string error;
    f.pool.request({b, 44100}, [&](base::Result<SampleHandle> r, const LoadInfo&) {
        if (! r)
            error = r.error().message;
    });
    f.workers.drain();
    CHECK(error == Decoder::kNoMemory);
    CHECK(f.pool.residentBytes() <= f.pool.limitBytes());

    held.reset(); // a is unreferenced now: b may evict it
    bool ok = false;
    f.pool.request({b, 44100}, [&](base::Result<SampleHandle> r, const LoadInfo&) { ok = r.ok(); });
    f.workers.drain();
    CHECK(ok);
    CHECK(f.pool.find(a, 44100) == nullptr);
    CHECK(f.pool.bufferCount() == 1);
    CHECK(f.pool.collect() == 1); // cache budget 0: b (unreferenced) goes too
    CHECK(f.pool.collect() == 0); // nothing reached zero since
    CHECK(f.pool.residentBytes() == 0);
}

TEST_CASE("lib.pool: a cancelled request gets Cancelled at once; the decode stops when nobody waits",
          "[library][pool]")
{
    Fixture f;
    const auto file = writeSample(f.samples() / "long.wav", 44100 * 20, 100, 2); // 20 s stereo
    std::vector<std::string> results;
    const auto a = f.pool.request({file, 48000}, [&](base::Result<SampleHandle> r, const LoadInfo&) {
        results.push_back(r ? "ok" : r.error().message);
    });
    const auto b = f.pool.request({file, 48000}, [&](base::Result<SampleHandle> r, const LoadInfo&) {
        results.push_back(r ? "ok" : r.error().message);
    });
    CHECK(f.pool.progress(a) >= 0.0f);
    CHECK(f.pool.progress(a) <= 1.0f);
    f.pool.cancel(a);
    REQUIRE(results.size() == 1);
    CHECK(results[0] == Decoder::kCancelled);
    CHECK(f.pool.progress(a) == 1.0f); // unknown now
    f.pool.cancel(a);                  // twice: nothing
    f.pool.cancel(b);
    REQUIRE(results.size() == 2);
    f.workers.drain();
    CHECK(results.size() == 2); // no late delivery
    // A request after the cancel decodes afresh (never joins the cancelled job).
    bool ok = false;
    f.pool.request({file, 48000}, [&](base::Result<SampleHandle> r, const LoadInfo&) { ok = r.ok(); });
    f.workers.drain();
    CHECK(ok);
}

TEST_CASE("lib.tracks: loads install, supersede and clear slots; missing files and ids report an error",
          "[library][tracks]")
{
    Fixture f;
    writeSample(f.samples() / "a.wav", 1000, 100);
    writeSample(f.samples() / "b.wav", 1000, 300);
    model::SampleRef a {"sha256:a", "$Lib/Samples/a.wav", "a", {}};
    model::SampleRef b {"sha256:b", "$Lib/Samples/b.wav", "b", {}};
    model::SampleRef gone {"sha256:c", "$Lib/Samples/gone.wav", "gone", {}};
    auto project = projectWith({{3, a}});
    f.tracks.sync(*project, sc(0), tr(3), 44100);
    CHECK(f.tracks.loading(sc(0), tr(3)));
    CHECK(f.tracks.path(sc(0), tr(3)) == a.path);
    f.workers.drain();
    const auto* ba = f.tracks.current(sc(0), tr(3));
    REQUIRE(ba != nullptr);
    CHECK(f.engine.at(0, 3) == ba);

    // Two quick changes: only the last one is installed, and only its done runs.
    project->samples.push_back(b);
    std::vector<std::string> done;
    auto record = [&](SceneIndex, TrackIndex, base::Result<SampleHandle> r, const LoadInfo& info) {
        done.push_back(r ? info.file.filename().string() : r.error().message);
    };
    project->scenes[0].tracks[3].playback.sample = b.id;
    f.tracks.sync(*project, sc(0), tr(3), 44100, record);
    project->scenes[0].tracks[3].playback.sample = a.id;
    f.tracks.sync(*project, sc(0), tr(3), 44100, record); // same as held, but a load is in flight: supersedes it
    f.workers.drain();
    CHECK(f.tracks.current(sc(0), tr(3)) == ba);
    CHECK(done == std::vector<std::string> {"a.wav"});

    project->scenes[0].tracks[3].playback.sample = {};
    f.tracks.sync(*project, sc(0), tr(3), 44100);
    CHECK(f.tracks.current(sc(0), tr(3)) == nullptr);
    CHECK(f.engine.at(0, 3) == nullptr);
    CHECK(ba->refs.load() == 0);

    // A file that is gone, an id the pool does not list, a path outside every root: errors, empty slots.
    project->samples.push_back(gone);
    project->scenes[0].tracks[4].playback.sample = gone.id;
    project->scenes[0].tracks[5].playback.sample = "sha256:unknown";
    done.clear();
    f.tracks.sync(*project, sc(0), tr(4), 44100, record);
    f.tracks.sync(*project, sc(0), tr(5), 44100, record);
    f.tracks.load(sc(1), tr(0), "$Lib/../../etc/passwd", 44100, record);
    f.workers.drain();
    CHECK(done == std::vector<std::string>(3, SamplePool::kNotFound));
    CHECK(f.tracks.current(sc(0), tr(4)) == nullptr);
    CHECK(f.tracks.error(sc(0), tr(4)) == SamplePool::kNotFound);
    CHECK(f.tracks.error(sc(1), tr(0)) == SamplePool::kNotFound);
    // The failed slot is not retried by every sync (only an explicit load or a model change retries).
    f.tracks.sync(*project, sc(0), tr(4), 44100, record);
    CHECK_FALSE(f.tracks.loading(sc(0), tr(4)));

    // A non-SAMPLE track plays no sample.
    project->scenes[0].tracks[6].playback.sample = b.id;
    project->scenes[0].tracks[6].type = model::TrackType::Midi;
    f.tracks.sync(*project, sc(0), tr(6), 44100);
    CHECK_FALSE(f.tracks.loading(sc(0), tr(6)));

    // cancel() keeps what the slot holds.
    f.tracks.load(sc(2), tr(0), b.path, 44100);
    f.workers.drain();
    const auto* bb = f.tracks.current(sc(2), tr(0));
    REQUIRE(bb != nullptr);
    f.tracks.load(sc(2), tr(0), a.path, 44100, record);
    f.tracks.cancel(sc(2), tr(0));
    f.workers.drain();
    CHECK(f.tracks.current(sc(2), tr(0)) == bb);
    CHECK_FALSE(f.tracks.loading(sc(2), tr(0)));
}

TEST_CASE("lib.tracks: a loadFile in flight lands through syncs to what the model named when it started (a finished "
          "take or a BROWSE load decodes before the model names its file); a new choice of the model supersedes it",
          "[library][tracks]")
{
    Fixture f;
    writeSample(f.samples() / "a.wav", 1000, 100);
    writeSample(f.samples() / "b.wav", 1100, 300);
    model::SampleRef a {"sha256:a", "$Lib/Samples/a.wav", "a", {}};
    model::SampleRef b {"sha256:b", "$Lib/Samples/b.wav", "b", {}};
    auto project = projectWith({{3, a}, {6, a}, {7, a}, {8, a}});
    project->samples.push_back(b);
    for (const int t : {3, 6, 7, 8})
        f.tracks.sync(*project, sc(0), tr(t), 44100);
    f.workers.drain();
    const auto take = [&](int n) {
        return writeSample(f.tmp.dir() / "Lib" / "Recordings" / ("REC S01 T0" + std::to_string(n) + " 001.wav"),
                           2000 + n, 200);
    };
    std::vector<int> done;
    const auto record = [&](int t) {
        return [&done, t](SceneIndex, TrackIndex, base::Result<SampleHandle> r, const LoadInfo&) {
            if (r)
                done.push_back(t);
        };
    };
    // Track 4 holds a.wav and track 5 nothing: the model still names that while their takes decode (another
    // assignment re-syncs every track, as EngineSync does when the pool grows).
    f.tracks.loadFile(sc(0), tr(3), take(4), 44100, record(3));
    f.tracks.loadFile(sc(0), tr(4), take(5), 44100, record(4));
    for (const int t : {3, 4})
        f.tracks.sync(*project, sc(0), tr(t), 44100);
    // Track 7 was loading b.wav for the model when its take started: the model names b.wav.
    project->scenes[0].tracks[6].playback.sample = b.id;
    f.tracks.sync(*project, sc(0), tr(6), 44100);
    f.tracks.loadFile(sc(0), tr(6), take(7), 44100, record(6));
    f.tracks.sync(*project, sc(0), tr(6), 44100);
    // Track 8: a BROWSE load over a BROWSE load still in flight; the model still names a.wav.
    f.tracks.loadFile(sc(0), tr(7), take(8), 44100, record(70));
    f.tracks.loadFile(sc(0), tr(7), take(9), 44100, record(7));
    f.tracks.sync(*project, sc(0), tr(7), 44100);
    // Track 9: the model's choice changes while its take decodes (b.wav assigned there): that supersedes the take.
    f.tracks.loadFile(sc(0), tr(8), take(6), 44100, record(8));
    project->scenes[0].tracks[8].playback.sample = b.id;
    f.tracks.sync(*project, sc(0), tr(8), 44100);
    f.workers.drain();
    std::sort(done.begin(), done.end());
    CHECK(done == std::vector<int> {3, 4, 6, 7});
    const auto frames = [&](int t) -> std::int64_t {
        const auto* held = f.tracks.current(sc(0), tr(t));
        return held != nullptr ? held->frames : -1;
    };
    CHECK(frames(3) == 2004);
    CHECK(frames(4) == 2005);
    CHECK(frames(6) == 2007);
    CHECK(frames(7) == 2009);
    CHECK(frames(8) == 1100);
    CHECK(f.tracks.path(sc(0), tr(3)) == "$Lib/Recordings/REC S01 T04 001.wav");
    // Landed, the slot holds the take: a sync to the model's old choice now loads that again (the caller's model
    // edit is what keeps the take).
    f.tracks.sync(*project, sc(0), tr(3), 44100);
    f.workers.drain();
    CHECK(frames(3) == 1000);
}

TEST_CASE("lib.tracks: an exchange moves two slots, and a load in flight lands on its track's new lane",
          "[library][tracks][track-exchange]")
{
    Fixture f;
    writeSample(f.samples() / "a.wav", 1000, 100);
    writeSample(f.samples() / "b.wav", 1000, 300);
    model::SampleRef a {"sha256:a", "$Lib/Samples/a.wav", "a", {}};
    model::SampleRef b {"sha256:b", "$Lib/Samples/b.wav", "b", {}};
    auto project = projectWith({{3, a}, {5, b}});
    f.tracks.sync(*project, sc(0), tr(3), 44100);
    f.workers.drain();
    const auto* ba = f.tracks.current(sc(0), tr(3));
    REQUIRE(ba != nullptr);
    f.tracks.sync(*project, sc(0), tr(5), 44100); // b still loading when the tracks exchange
    REQUIRE(f.tracks.loading(sc(0), tr(5)));
    const int installs = f.engine.installs;

    std::swap(project->scenes[0].tracks[3], project->scenes[0].tracks[5]);
    f.tracks.exchange(sc(0), tr(3), tr(5));
    CHECK(f.engine.installs == installs); // nothing installed: the engine moves its own references
    CHECK(f.tracks.current(sc(0), tr(5)) == ba);
    CHECK(f.tracks.path(sc(0), tr(5)) == a.path);
    CHECK(f.tracks.loading(sc(0), tr(3)));
    CHECK(f.tracks.path(sc(0), tr(3)) == b.path);
    f.tracks.sync(*project, sc(0), tr(3), 44100); // the model's choice is what each slot holds or loads
    f.tracks.sync(*project, sc(0), tr(5), 44100);
    f.workers.drain();
    CHECK_FALSE(f.tracks.loading(sc(0), tr(3)));
    REQUIRE(f.tracks.current(sc(0), tr(3)) != nullptr);
    CHECK(f.tracks.current(sc(0), tr(3)) != ba);
    CHECK(f.engine.at(0, 3) == f.tracks.current(sc(0), tr(3))); // b was installed on track 3, where it went
    CHECK(f.engine.at(0, 5) == nullptr);
    CHECK(f.engine.installs == installs + 1);
    CHECK(f.tracks.current(sc(0), tr(5)) == ba);
}

TEST_CASE("lib.tracks: a BROWSE load hashes the file and makes its pool entry; aliases and the bundle resolve",
          "[library][tracks]")
{
    Fixture f;
    const auto file = writeSample(f.samples() / "Drums" / "snare.wav", 2205, 200, 2, 48000);
    model::SampleRef ref;
    f.tracks.loadFile(sc(4), tr(7), file, 44100,
                      [&](SceneIndex s, TrackIndex t, base::Result<SampleHandle> r, const LoadInfo& info) {
                          REQUIRE(r.ok());
                          CHECK(s.value() == 4);
                          CHECK(t.value() == 7);
                          CHECK(r.value()->channels == 2);
                          CHECK(r.value()->sampleRate == 44100);
                          CHECK(info.resampled);
                          ref = f.tracks.refFor(file, info);
                      });
    f.workers.drain();
    CHECK(ref.id == contentIdOfFile(file).value());
    CHECK(ref.path == "$Lib/Samples/Drums/snare.wav");
    CHECK(ref.name == "snare");
    CHECK(f.tracks.path(sc(4), tr(7)) == ref.path);

    // The same sample through the bundle and an external volume.
    const auto inBundle = writeSample(f.tmp.dir() / "Song.sixteen" / "samples" / "x.wav", 500);
    const auto onDisk = writeSample(f.tmp.dir() / "emmc" / "Samples" / "y.wav", 600);
    int ok = 0;
    auto count = [&](SceneIndex, TrackIndex, base::Result<SampleHandle> r, const LoadInfo&) { ok += r ? 1 : 0; };
    f.tracks.load(sc(0), tr(0), "$Bundle/x.wav", 44100, count);
    f.tracks.load(sc(0), tr(1), "$Ext:INTERNAL/Samples/y.wav", 44100, count);
    f.tracks.load(sc(0), tr(2), onDisk.string(), 44100, count); // absolute (an imported stock sample)
    f.workers.drain();
    CHECK(ok == 3);
    CHECK(f.tracks.current(sc(0), tr(0))->frames == 500);
    CHECK(f.tracks.current(sc(0), tr(1)) == f.tracks.current(sc(0), tr(2)));
    CHECK(f.tracks.refFor(inBundle, {}).path == "$Bundle/x.wav");
    CHECK(f.tracks.refFor(onDisk, {}).path == "$Ext:INTERNAL/Samples/y.wav");
}

TEST_CASE("lib.tracks: retryFailed loads the samples that were missing once their volume is back", "[library][tracks]")
{
    Fixture f;
    model::SampleRef ref;
    ref.id = "sha256:stick";
    ref.path = "$Ext:sda1/Kicks/k.wav";
    auto p = projectWith({{3, ref}});
    f.tracks.sync(*p, sc(0), tr(3), 44100);
    f.workers.drain();
    CHECK(f.tracks.current(sc(0), tr(3)) == nullptr);
    CHECK_FALSE(f.tracks.error(sc(0), tr(3)).empty());
    f.tracks.syncAll(*p, 44100); // the same path again: left alone
    CHECK_FALSE(f.tracks.loading(sc(0), tr(3)));

    writeSample(f.tmp.dir() / "stick" / "Kicks" / "k.wav", 700);
    auto roots = f.tracks.roots();
    roots.externals["sda1"] = f.tmp.dir() / "stick";
    f.tracks.setRoots(roots);
    CHECK(f.tracks.retryFailed(*p, 44100) == 1);
    f.workers.drain();
    REQUIRE(f.tracks.current(sc(0), tr(3)) != nullptr);
    CHECK(f.tracks.current(sc(0), tr(3))->frames == 700);
    CHECK(f.tracks.error(sc(0), tr(3)).empty());
    CHECK(f.tracks.retryFailed(*p, 44100) == 0);
}

TEST_CASE("lib.tracks: a save that copies the samples keeps what is loaded, under the copies' names", "[library][tracks]")
{
    Fixture f;
    const auto from = writeSample(f.samples() / "kick.wav");
    const auto stays = writeSample(f.samples() / "hat.wav", 2205, 880);
    auto project = projectWith({{0, {"sha256:kick", "$Lib/Samples/kick.wav", "kick", {}}},
                                {1, {"sha256:kick", "$Lib/Samples/kick.wav", "kick", {}}},
                                {2, {"sha256:hat", "$Lib/Samples/hat.wav", "hat", {}}}});
    f.tracks.syncAll(*project, 44100);
    f.workers.drain();
    const auto* kick = f.tracks.current(sc(0), tr(0));
    const auto* hat = f.tracks.current(sc(0), tr(2));
    REQUIRE((kick != nullptr && hat != nullptr));
    const int installs = f.engine.installs;

    auto roots = f.roots();
    roots.bundle = f.tmp.dir() / "Other.sixteen"; // SAVE AS
    const auto to = roots.bundle / "samples" / "kick.wav";
    fs::create_directories(to.parent_path());
    fs::copy_file(from, to);
    f.tracks.saved(roots, *project, {{{"sha256:other", "$Lib/Samples/kick.wav"}, "$Bundle/other.wav"}});
    CHECK(f.tracks.path(sc(0), tr(0)) == "$Lib/Samples/kick.wav"); // that is another recording, which had this path
    f.tracks.saved(roots, *project, {{{"sha256:kick", "$Lib/Samples/kick.wav"}, "$Bundle/kick.wav"}});
    for (auto& ref : project->samples)
        if (ref.id == "sha256:kick")
            ref.path = "$Bundle/kick.wav";
    fs::remove(from); // nothing needs it any more
    f.tracks.syncAll(*project, 44100);
    CHECK(f.pool.pendingCount() == 0);
    f.workers.drain();
    CHECK(f.engine.installs == installs);
    for (const int t : {0, 1})
    {
        CHECK(f.tracks.current(sc(0), tr(t)) == kick);
        CHECK(f.tracks.path(sc(0), tr(t)) == "$Bundle/kick.wav");
        CHECK(f.tracks.file(sc(0), tr(t)) == to);
        CHECK(f.tracks.error(sc(0), tr(t)).empty());
    }
    CHECK(f.tracks.current(sc(0), tr(2)) == hat);
    CHECK(f.tracks.file(sc(0), tr(2)) == stays);
    CHECK(f.pool.find(to, 44100) == kick); // another track that takes the copy has it at once

    // The next SAVE AS copies nothing, but $Bundle is another folder.
    auto next = roots;
    next.bundle = f.tmp.dir() / "Third.sixteen";
    fs::create_directories(next.bundle);
    fs::copy(roots.bundle, next.bundle, fs::copy_options::recursive);
    f.tracks.saved(next, *project, {});
    f.tracks.syncAll(*project, 44100);
    f.workers.drain();
    CHECK(f.engine.installs == installs);
    CHECK(f.tracks.current(sc(0), tr(0)) == kick);
    CHECK(f.tracks.file(sc(0), tr(0)) == next.bundle / "samples" / "kick.wav");
}

TEST_CASE("lib.tracks: a file that a save has copied into the project is the project's sample still", "[library][tracks]")
{
    Fixture f;
    const auto file = writeSample(f.samples() / "kick.wav");
    LoadInfo info;
    info.contentId = contentIdOfFile(file).value();
    const auto project = projectWith({{0, {info.contentId, "$Bundle/kick.wav", "kick", {}}}});
    CHECK(f.tracks.refFor(file, info, project.get()).id == info.contentId + "#2"); // the same audio in another place
    const std::string before = "$Lib/Samples/kick.wav";
    f.tracks.placeBefore = [&](const model::SampleRef& ref) { return ref.path == "$Bundle/kick.wav" ? &before : nullptr; };
    CHECK(f.tracks.refFor(file, info, project.get()) == project->samples[0]);
}

TEST_CASE("lib.tracks: a load that the player asked for goes on through a save", "[library][tracks]")
{
    Fixture f;
    const auto next = writeSample(f.samples() / "next.wav", 700);
    auto project = projectWith({{0, {"sha256:gone", "$Lib/Samples/gone.wav", "gone", {}}}});
    f.tracks.sync(*project, sc(0), tr(0), 44100);
    f.workers.drain();
    REQUIRE(f.tracks.current(sc(0), tr(0)) == nullptr);
    int loaded = 0;
    f.tracks.loadFile(sc(0), tr(0), next, 44100,
                      [&](SceneIndex, TrackIndex, base::Result<SampleHandle> r, const LoadInfo&) { loaded += r ? 1 : 0; });
    REQUIRE(f.tracks.loading(sc(0), tr(0)));
    f.tracks.saved(f.roots(), *project, {{{"sha256:gone", "$Lib/Samples/gone.wav"}, "$Bundle/gone.wav"}});
    project->samples[0].path = "$Bundle/gone.wav";
    f.tracks.sync(*project, sc(0), tr(0), 44100); // what the track plays has not changed
    f.workers.drain();
    CHECK(loaded == 1);
    REQUIRE(f.tracks.current(sc(0), tr(0)) != nullptr);
    CHECK(f.tracks.current(sc(0), tr(0))->frames == 700);
}

TEST_CASE("lib.tracks: another recording at a sample's place is not played from what was loaded there", "[library][tracks]")
{
    Fixture f;
    f.tracks.verify = [](const model::SampleRef&) { return false; }; // the project's own disk, as far as anyone knows
    const auto file = writeSample(f.samples() / "kick.wav", 700);
    const auto first = contentIdOfFile(file);
    REQUIRE(first);
    const auto one = projectWith({{0, {first.value(), "$Lib/Samples/kick.wav", "kick", {}}}});
    f.tracks.sync(*one, sc(0), tr(0), 44100);
    f.workers.drain();
    REQUIRE(f.tracks.current(sc(0), tr(0)) != nullptr);
    const bool here = GENERATE(true, false); // the other stick has the other project's sample, or one of that name only
    CAPTURE(here);
    writeSample(file, 900); // another stick is in its place
    const auto second = contentIdOfFile(file);
    REQUIRE(second);
    const int track = GENERATE(0, 1);
    CAPTURE(track);
    const auto two =
        projectWith({{track, {here ? second.value() : "sha256:0123", "$Lib/Samples/kick.wav", "kick", {}}}});
    f.tracks.sync(*two, sc(0), tr(track), 44100);
    f.workers.drain();
    REQUIRE(f.tracks.current(sc(0), tr(track)) != nullptr);
    CHECK(f.tracks.current(sc(0), tr(track))->frames == 900);
    CHECK(f.tracks.different(sc(0), tr(track)) == (! here && track == 0)); // on track 2 it was not asked for
}

TEST_CASE("lib.tracks: retryFailed looks again for the project's recording where another one was", "[library][tracks]")
{
    Fixture f;
    f.tracks.verify = [](const model::SampleRef&) { return true; };
    const auto file = writeSample(f.samples() / "kick.wav", 700);
    const auto id = contentIdOfFile(file);
    REQUIRE(id);
    fs::rename(file, f.tmp.dir() / "own.wav");
    writeSample(file, 900);
    const auto project = projectWith({{0, {id.value(), "$Lib/Samples/kick.wav", "kick", {}}}});
    f.tracks.sync(*project, sc(0), tr(0), 44100);
    f.workers.drain();
    REQUIRE(f.tracks.different(sc(0), tr(0)));
    CHECK(f.tracks.retryFailed(*project, 44100) == 0); // the same file still
    fs::rename(f.tmp.dir() / "own.wav", file);
    CHECK(f.tracks.retryFailed(*project, 44100) == 1);
    f.workers.drain();
    CHECK_FALSE(f.tracks.different(sc(0), tr(0)));
    REQUIRE(f.tracks.current(sc(0), tr(0)) != nullptr);
    CHECK(f.tracks.current(sc(0), tr(0))->frames == 700);
}

TEST_CASE("lib.tracks: a slot knows that it holds another recording than the project's", "[library][tracks]")
{
    Fixture f;
    std::string told;
    f.tracks.onDifferent = [&](const std::string& name) { told = name; };
    f.tracks.verify = [](const model::SampleRef&) { return true; };
    const auto file = writeSample(f.samples() / "kick.wav");
    const auto id = contentIdOfFile(file);
    REQUIRE(id);
    const auto project = projectWith({{0, {id.value(), "$Lib/Samples/kick.wav", "kick", {}}},
                                      {1, {"sha256:0123", "$Lib/Samples/kick.wav", "kick", {}}}});
    f.tracks.sync(*project, sc(0), tr(0), 44100);
    f.workers.drain();
    CHECK_FALSE(f.tracks.different(sc(0), tr(0)));
    CHECK(told.empty());
    f.tracks.sync(*project, sc(0), tr(1), 44100);
    f.workers.drain();
    CHECK(f.tracks.different(sc(0), tr(1)));
    CHECK(told == "kick");
}

TEST_CASE("lib.tracks: a slot tells its recording from another one that has its path", "[library][tracks]")
{
    Fixture f;
    const auto file = writeSample(f.samples() / "kick.wav");
    const auto id = contentIdOfFile(file);
    REQUIRE(id);
    f.tracks.loadFile(sc(0), tr(0), file, 44100);
    f.workers.drain();
    CHECK(f.tracks.holds(sc(0), tr(0), id.value()));
    CHECK(f.tracks.holds(sc(0), tr(0), id.value() + "#3")); // a copy of it
    CHECK_FALSE(f.tracks.holds(sc(0), tr(0), "sha256:0123"));
    CHECK(f.tracks.holds(sc(0), tr(0), "stock 12")); // an id that is no content id does not say

    const auto* buffer = f.tracks.current(sc(0), tr(0));
    const auto loaded = f.pool.stamp(file, 44100, buffer);
    const auto now = FileStamp::of(file);
    REQUIRE((loaded && now));
    CHECK(loaded->same(*now));
    CHECK_FALSE(f.pool.stamp(file, 44100, nullptr));
    fs::last_write_time(file, fs::last_write_time(file) - std::chrono::minutes(1));
    CHECK_FALSE(loaded->same(FileStamp::of(file).value()));
    CHECK_FALSE(FileStamp::of(f.samples() / "gone.wav"));
}

TEST_CASE("lib.tracks: a stock .wav.dat sidecar gives the sample's BPM and bars", "[library][tracks]")
{
    using namespace services::interop::sp16;
    Fixture f;
    const auto file = writeSample(f.samples() / "loop.wav", 4410);
    Node n;
    n.type = "SampleAdjunctData";
    n.props = {{"bar", Var::ofDouble(2.0)}, {"bpm", Var::ofDouble(126.5)}, {"sampleNum", Var::ofInt(4410)}};
    const auto bytes = encodeTree(n);
    std::vector<unsigned char> raw(bytes.size());
    std::memcpy(raw.data(), bytes.data(), bytes.size());
    REQUIRE(libtest::writeFile(fs::path(file.string() + ".dat"), raw));
    LoadInfo got;
    f.tracks.loadFile(sc(0), tr(0), file, 44100,
                      [&](SceneIndex, TrackIndex, base::Result<SampleHandle> r, const LoadInfo& info) {
                          REQUIRE(r.ok());
                          got = info;
                      });
    f.workers.drain();
    CHECK(got.sidecarBpm == 126.5);
    CHECK(got.sidecarBars == 2.0);
}

TEST_CASE("lib.tracks: syncAll at a new engine rate reloads every slot; collect frees the old buffers",
          "[library][tracks]")
{
    SamplePool::Config config;
    config.cacheBytes = 0;
    Fixture f(config);
    writeSample(f.samples() / "a.wav", 4410);
    model::SampleRef ref {"sha256:a", "$Lib/Samples/a.wav", "a", {}};
    auto project = projectWith({{0, ref}, {15, ref}});
    f.tracks.syncAll(*project, 44100);
    f.workers.drain();
    const auto* at44 = f.tracks.current(sc(0), tr(0));
    REQUIRE(at44 != nullptr);
    f.tracks.syncAll(*project, 48000);
    CHECK(f.tracks.current(sc(0), tr(0)) == at44); // keeps playing until the new one is in
    f.workers.drain();
    const auto* at48 = f.tracks.current(sc(0), tr(15));
    REQUIRE(at48 != nullptr);
    CHECK(at48->sampleRate == 48000);
    CHECK(f.engine.at(0, 0) == at48);
    CHECK(at44->refs.load() == 0);
    CHECK(f.pool.collect() == 1);
    CHECK(f.pool.bufferCount() == 1);
}

TEST_CASE("lib.workers: jobs run off the caller's thread; completions run on pump(); the event wakes a loop",
          "[library][workers]")
{
    Workers w(2);
    REQUIRE(w.threads() == 2);
    const auto self = std::this_thread::get_id();
    std::atomic<int> ran {0}, onCaller {0}; // Catch2 assertions are not thread-safe: count, check here
    int completed = 0;
    for (int i = 0; i < 20; ++i)
        w.run(
            [&] {
                onCaller += std::this_thread::get_id() == self ? 1 : 0;
                ++ran;
            },
            [&] {
                CHECK(std::this_thread::get_id() == self);
                ++completed;
            });
    while (ran.load() < 20)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    while (! w.idle() && w.completionEvent().consume() == 0)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    w.drain();
    CHECK(onCaller.load() == 0);
    CHECK(completed == 20);
    CHECK(w.idle());
    CHECK(w.pump() == 0);
    w.post([&] { ++completed; });
    CHECK(w.pump() == 1);
    CHECK(completed == 21);
}

TEST_CASE("lib.workers: after drain() nothing a job held is left on its worker", "[library][workers]")
{
    // An import's temporary copy goes with the last owner of the import, which can be the job itself.
    struct Slow
    {
        explicit Slow(std::atomic<int>& count) : left(count) { ++left; }
        ~Slow()
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            --left;
        }
        std::atomic<int>& left;
    };
    std::atomic<int> left {0};
    Workers w(2);
    for (int i = 0; i < 4; ++i)
    {
        auto held = std::make_shared<Slow>(left);
        w.run([held = std::move(held)] { (void) held; }); // the worker is its only owner
        w.drain();
        CHECK(left.load() == 0);
        CHECK(w.idle());
    }
}

TEST_CASE("lib.locations: aliases split, join and resolve; unsafe paths never leave their root", "[library][locations]")
{
    SampleRoots roots;
    roots.library = "/lib";
    roots.bundle = "/songs/A.sixteen";
    roots.externals["sda1"] = "/media/stick";
    for (const char* s : {"$Lib/Samples/k.wav", "$Bundle/x.wav", "$Ext:sda1/PIONEER DJ SAMPLER/Samples/a.wav",
                          "/abs/olute.wav", "relative.wav", "$Lib", "$Lib/", "$Ext:/x", "$Ext:name", "", "$Int0/%Smp/a"})
        CHECK(joinLocation(splitLocation(s)) == s);
    CHECK(splitLocation("$Ext:sda1/a/b.wav") == SampleLocation {LocationKind::External, "sda1", "a/b.wav"});
    CHECK(resolveSamplePath("$Lib/Samples/k.wav", roots) == fs::path("/lib/Samples/k.wav"));
    CHECK(resolveSamplePath("$Bundle/x.wav", roots) == fs::path("/songs/A.sixteen/samples/x.wav"));
    CHECK(resolveSamplePath("$Ext:sda1/a/b.wav", roots) == fs::path("/media/stick/a/b.wav"));
    CHECK(resolveSamplePath("/abs/olute.wav", roots) == fs::path("/abs/olute.wav"));
    for (const char* bad : {"$Lib/../etc/passwd", "$Lib/a//b.wav", "$Lib/./a.wav", "$Lib/a\\..\\b", "$Ext:nope/a.wav",
                            "$Bundle/a/..", "relative.wav", "$Int0/%Smp/Kicks/k1.wav", ""})
    {
        INFO(bad);
        CHECK_FALSE(resolveSamplePath(bad, roots).has_value());
    }
    CHECK_FALSE(resolveSamplePath("$Bundle/x.wav", SampleRoots {}).has_value());

    CHECK(modelPathOf("/lib/Samples/k.wav", roots) == "$Lib/Samples/k.wav");
    CHECK(modelPathOf("/songs/A.sixteen/samples/sub/x.wav", roots) == "$Bundle/sub/x.wav");
    CHECK(modelPathOf("/media/stick/a.wav", roots) == "$Ext:sda1/a.wav");
    CHECK(modelPathOf("/libx/a.wav", roots) == "/libx/a.wav");
    roots.externals["inner"] = "/lib/Samples/Stock";
    CHECK(modelPathOf("/lib/Samples/Stock/a.wav", roots) == "$Ext:inner/a.wav"); // the most specific root

    CHECK(safeFileName("a/b:c*?.wav") == "a_b_c__.wav");
    CHECK(safeFileName(" ..x.. ") == "x");
    CHECK(safeFileName("...") == "sample");
    CHECK(safeFileName(std::string(100, 'k') + ".wav").size() == 64);
    CHECK(safeFileName(std::string(100, 'k') + ".wav").ends_with(".wav"));
    CHECK_FALSE(contentIdOfFile("/nonexistent/file.wav").ok());
    for (const char* name : {"KICKDR~1.WAV", "kickd~12.wav", "A~1"})
        CHECK(isShortName(name));
    for (const char* name : {"", "Kick.wav", "~", "KICKDR~.WAV", "Long name~1.wav", "KICK~1.WAVE", "KICK~1.WAV.dat", "a~b.wav"})
        CHECK_FALSE(isShortName(name));
    CHECK(hasShortName("samples/KICKDR~1.WAV"));
    CHECK(hasShortName("DRUMPA~1/Kick.wav"));
    CHECK_FALSE(hasShortName("samples/Kick.wav"));
}

TEST_CASE("lib.locations: a volume's reference is also looked for in the folders its name stood for before",
          "[library][locations]")
{
    libtest::TempDir tmp("older-roots");
    const fs::path stick = tmp.dir();
    const auto samples = stick / "PIONEER DJ SAMPLER" / "Samples";
    SampleRoots roots;
    roots.externals["USB"] = samples; // the stick had no such folder when the project was saved
    roots.olderExternals["USB"] = {stick};
    const auto touch = [](const fs::path& file)
    {
        fs::create_directories(file.parent_path());
        std::ofstream(file) << "x";
    };
    touch(stick / "Drums" / "kick.wav");
    CHECK(resolveSamplePath("$Ext:USB/Drums/kick.wav", roots) == stick / "Drums" / "kick.wav");
    CHECK(resolveSamplePath("$Ext:USB/Drums/gone.wav", roots) == samples / "Drums" / "gone.wav");
    touch(samples / "Drums" / "kick.wav"); // both: today's folder
    CHECK(resolveSamplePath("$Ext:USB/Drums/kick.wav", roots) == samples / "Drums" / "kick.wav");
    CHECK_FALSE(resolveSamplePath("$Ext:USB/../kick.wav", roots).has_value());
}

TEST_CASE("lib.locations: a sample in a program's own folder on a stick is found where the start menu puts it",
          "[library][locations][older-data]")
{
    libtest::TempDir tmp("moved-data");
    const fs::path stick = tmp.dir();
    SampleRoots roots;
    roots.externals["sda1"] = stick;
    const auto touch = [](const fs::path& file)
    {
        fs::create_directories(file.parent_path());
        std::ofstream(file) << "x";
    };
    const auto now = stick / "data" / "driftos" / "Samples" / "kick.wav";
    const auto before = stick / "driftos-data" / "driftos" / "Samples" / "kick.wav";
    const auto resolved = [&](std::string_view path) { return resolveSamplePath(path, roots); };
    CHECK(resolved("$Ext:sda1/driftos-data/driftos/Samples/kick.wav") == before); // gone: the place it is known by
    touch(now);
    CHECK(resolved("$Ext:sda1/driftos-data/driftos/Samples/kick.wav") == now);
    touch(stick / "data" / "hdslaveos-sp16" / "Samples" / "snare.wav");
    CHECK(resolved("$Ext:sda1/hdslaveos-sp16-data/hdslaveos-sp16/Samples/snare.wav") ==
          stick / "data" / "hdslaveos-sp16" / "Samples" / "snare.wav");
    touch(stick / "data" / "2" / "kick.wav"); // only a whole name
    CHECK(resolved("$Ext:sda1/driftos-data2/kick.wav") == stick / "driftos-data2" / "kick.wav");
    touch(before);
    CHECK(resolved("$Ext:sda1/driftos-data/driftos/Samples/kick.wav") == before);

    // On a stick that is not the start menu's the name stands for its Samples folder first.
    roots.externals["sda1"] = stick / "PIONEER DJ SAMPLER" / "Samples";
    roots.olderExternals["sda1"] = {stick};
    fs::remove(before);
    CHECK(resolved("$Ext:sda1/driftos-data/driftos/Samples/kick.wav") == now);
}

TEST_CASE("lib.locations: the library's files stay found in the folders it had before", "[library][locations][older-data]")
{
    libtest::TempDir tmp("older-library");
    const auto now = tmp / "data", before = tmp / "driftos-data", first = tmp / "first-data";
    SampleRoots roots;
    roots.library = now;
    roots.olderLibraries = {before, first};
    roots.externals["stick"] = tmp.dir();
    const auto touch = [](const fs::path& file)
    {
        fs::create_directories(file.parent_path());
        std::ofstream(file) << "x";
    };
    touch(before / "Samples" / "kick.wav");
    touch(first / "Samples" / "kick.wav");
    touch(first / "Samples" / "snare.wav");
    CHECK(resolveSamplePath("$Lib/Samples/kick.wav", roots) == before / "Samples" / "kick.wav");
    CHECK(resolveSamplePath("$Lib/Samples/snare.wav", roots) == first / "Samples" / "snare.wav");
    CHECK(resolveSamplePath("$Lib/Samples/gone.wav", roots) == now / "Samples" / "gone.wav");
    // The same reference either way, so it holds when a launcher moves the folder.
    CHECK(modelPathOf(before / "Samples" / "kick.wav", roots) == "$Lib/Samples/kick.wav");
    CHECK(modelPathOf(first / "Samples" / "snare.wav", roots) == "$Lib/Samples/snare.wav");
    CHECK(modelPathOf(first / "Samples" / "kick.wav", roots) == "$Ext:stick/first-data/Samples/kick.wav"); // not that one
    touch(now / "Samples" / "kick.wav");
    CHECK(resolveSamplePath("$Lib/Samples/kick.wav", roots) == now / "Samples" / "kick.wav");
    CHECK(modelPathOf(before / "Samples" / "kick.wav", roots) == "$Ext:stick/driftos-data/Samples/kick.wav");
}

TEST_CASE("lib.audiofile: the header probe reads a file; audio file names", "[library][decoder]")
{
    libtest::TempDir tmp("probe");
    libtest::Spec s;
    s.container = libtest::Container::Aiff;
    s.channels = 2;
    s.encoding = PcmEncoding::S24;
    const auto file = tmp / "a.aif";
    REQUIRE(libtest::writeFile(file, libtest::encode(s, {libtest::noise(10000, 1), libtest::noise(10000, 2)})));
    auto info = probeAudioFile(file); // larger than the 4 KB head: reads past it
    REQUIRE(info.ok());
    CHECK(info.value().container == AudioContainer::Aiff);
    CHECK(info.value().frames == 10000);
    CHECK(probeAudioFile(tmp / "missing.wav").error().message == "File not found");
    CHECK_FALSE(probeAudioFile(tmp.dir()).ok()); // a folder
    CHECK(isAudioFileName("x.AIFC"));
    CHECK(isAudioFileName("x.wave"));
    CHECK(isAudioFileName("x.FLAC"));
    CHECK(isAudioFileName("x.mp3"));
    CHECK_FALSE(isAudioFileName("wav"));
    CHECK_FALSE(isAudioFileName(""));
}

TEST_CASE("lib.pool: the overview carries each bin's mean square, frame-weighted up the pyramid", "[library][pool]")
{
    // WAVEFORM STYLE TWO TONE's loudness band: a stereo buffer of 1,000 frames (the last finest bin is 40 frames
    // short), left a ramp, right its negation halved, so every bin's power is known in closed form.
    constexpr std::int64_t frames = 1000;
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> b(dsp::allocateSampleBuffer(frames, 2, 44100));
    REQUIRE(b != nullptr);
    auto* l = dsp::writableChannel(b.get(), 0);
    auto* r = dsp::writableChannel(b.get(), 1);
    for (std::int64_t i = 0; i < frames; ++i)
    {
        l[i] = static_cast<float>(i) / frames;
        r[i] = -0.5f * l[i];
    }
    const auto expected = [&](std::int64_t first, std::int64_t end)
    {
        double sum = 0;
        for (auto i = first; i < end; ++i)
        {
            const auto a = static_cast<double>(l[i]), c = static_cast<double>(r[i]);
            sum += a * a + c * c;
        }
        return sum / static_cast<double>(2 * (end - first));
    };
    const auto o = Overview::build(*b);
    REQUIRE(o.levels.size() == 3); // 16, 4 and 1 bins of 64, 256 and 1,024 frames
    for (const auto& level : o.levels)
    {
        INFO("frames per bin " << level.framesPerBin);
        REQUIRE(level.power.size() == level.min.size());
        for (std::size_t k = 0; k < level.power.size(); ++k)
        {
            const auto first = static_cast<std::int64_t>(k) * level.framesPerBin;
            const auto end = std::min(frames, first + level.framesPerBin);
            CHECK(level.power[k] == Catch::Approx(expected(first, end)).epsilon(1e-5));
        }
    }
}

TEST_CASE("lib.pool: a 16-bit sample's overview equals its float reading's, mean square included", "[library][pool]")
{
    // 16-bit sample memory holds the buffer as int16; the overview (min, max and TWO TONE's mean square) reads it
    // through the same exact conversion the voices use.
    constexpr std::int64_t frames = 1000;
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> held(
        dsp::allocateSampleBuffer(frames, 2, 44100, dsp::SampleFormat::Int16));
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> twin(dsp::allocateSampleBuffer(frames, 2, 44100));
    REQUIRE(held != nullptr);
    REQUIRE(twin != nullptr);
    for (int c = 0; c < 2; ++c)
    {
        auto* q = dsp::writableInt16(held.get(), c);
        auto* f = dsp::writableChannel(twin.get(), c);
        REQUIRE(q != nullptr);
        REQUIRE(f != nullptr);
        for (std::int64_t i = 0; i < frames; ++i)
        {
            q[i] = static_cast<std::int16_t>((c == 0 ? 31 : -17) * (i - 500));
            f[i] = dsp::toFloat(q[i]);
        }
    }
    const auto a = Overview::build(*held), b = Overview::build(*twin);
    REQUIRE(a.levels.size() == b.levels.size());
    REQUIRE(a.levels.size() == 3);
    for (std::size_t n = 0; n < a.levels.size(); ++n)
    {
        INFO("level " << n);
        CHECK(a.levels[n].min == b.levels[n].min);
        CHECK(a.levels[n].max == b.levels[n].max);
        CHECK(a.levels[n].power == b.levels[n].power);
        CHECK(a.levels[n].power[0] > 0.0f);
    }
}

TEST_CASE("lib.pool: a bundled sample load in the save gap retries after commit",
          "[library][pool][store]")
{
    Fixture f;
    const auto bundle = f.roots().bundle;
    writeSample(bundle / "samples/x.wav");
    auto project = projectWith({{0, model::SampleRef {"x", "$Bundle/x.wav", "x", {}}}});
    services::store::AtomicWriter writer(bundle, services::store::AtomicWriter::Mode::Posix);
    REQUIRE(writer.writeFile("marker.txt", "new").ok());
    REQUIRE(writer.carryOver(bundle).ok());
    bool sawGap = false, resultSeen = false;
    writer.setFaultHook([&](services::store::AtomicWriter::Step step) {
        if (step != services::store::AtomicWriter::Step::Install)
            return services::store::AtomicWriter::Fault::None;
        REQUIRE_FALSE(fs::exists(bundle));
        sawGap = true;
        f.tracks.sync(*project, sc(0), tr(0), 44100,
                      [&](SceneIndex, TrackIndex, base::Result<SampleHandle> r, const LoadInfo&) {
                          CHECK_FALSE(r.ok());
                          resultSeen = true;
                      });
        f.workers.drain();
        return services::store::AtomicWriter::Fault::None;
    });
    REQUIRE(writer.commit().ok());
    CHECK(sawGap);
    CHECK(resultSeen);
    CHECK(fs::is_regular_file(bundle / "samples/x.wav"));
    CHECK(f.tracks.current(sc(0), tr(0)) == nullptr);
    CHECK_FALSE(f.tracks.error(sc(0), tr(0)).empty());
    f.tracks.retryBundleLoads(*project, 44100);
    f.workers.drain();
    CHECK(f.tracks.current(sc(0), tr(0)) != nullptr);
    CHECK(f.tracks.error(sc(0), tr(0)).empty());
}

TEST_CASE("lib.pool: a renamed take leaves no pending or cached audio at its reusable name", "[file-workflows]")
{
    Fixture f;
    const auto old = writeSample(f.samples() / "take.wav", 5000);
    const auto moved = f.samples() / "Intro.wav";
    int cancelled = 0, fresh = 0, retained = 0;
    f.pool.request({old, 44100}, [](auto result, const auto&) { REQUIRE(result.ok()); });
    f.workers.drain();
    for (const int rate : {44100, 48000})
        f.pool.request({old, static_cast<double>(rate)}, [&](auto result, const LoadInfo& info) {
            CHECK_FALSE(result.ok());
            CHECK(info.file == old);
            ++cancelled;
        });
    fs::rename(old, moved);
    f.pool.moved(old, moved);
    writeSample(old, 3000);
    f.pool.request({old, 44100}, [&](auto result, const LoadInfo& info) {
        REQUIRE(result.ok());
        CHECK(result.value().get()->frames == 3000);
        CHECK_FALSE(info.cached);
        ++fresh;
    });
    f.pool.request({moved, 44100}, [&](auto result, const LoadInfo& info) {
        REQUIRE(result.ok());
        CHECK(result.value().get()->frames == 5000);
        CHECK(info.cached);
        CHECK(info.file == moved);
        ++retained;
    });
    f.workers.drain();
    CHECK(cancelled == 2);
    CHECK(fresh == 1);
    CHECK(retained == 1);
}
