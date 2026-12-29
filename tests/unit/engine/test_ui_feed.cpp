// The UI feed's two parts (EngineConfig::feedFrames): its clock moves in every device period, the rest comes in whole
// snapshots at the interval asked for, and no peak, clip or trigger of the periods between is lost. PLAY and STOP bring
// a whole snapshot at once. Without an interval every period is a whole snapshot.
#include "base/rt/RealtimeContract.h"
#include "dsp/SampleBuffer.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <vector>

namespace
{
constexpr int kInterval = 4; // blocks

struct Rig
{
    std::unique_ptr<engine::Engine> e = std::make_unique<engine::Engine>();
    std::unique_ptr<engine::bridge::EngineBridge> b;
    std::vector<std::vector<float>> bufs;
    std::array<float*, engine::Engine::kOutputs> out {};
    dsp::SampleBuffer* sample = nullptr;

    explicit Rig(int blocks)
    {
        engine::EngineConfig config;
        config.feedFrames = blocks * engine::kBlockFrames;
        e->prepare(config);
        b = std::make_unique<engine::bridge::EngineBridge>(*e);
        bufs.assign(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
        for (std::size_t c = 0; c < bufs.size(); ++c)
            out[c] = bufs[c].data();
    }
    ~Rig()
    {
        b.reset();
        e.reset();
        if (sample != nullptr)
            dsp::freeSampleBuffer(sample);
    }
    // Clicks of growing height, one every 2000 frames.
    void clicks()
    {
        sample = dsp::allocateSampleBuffer(44100, 2, 44100.0);
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < 44100; ++i)
                dsp::writableChannel(sample, c)[i] = i % 2000 == 900 ? 0.2f + 0.03f * static_cast<float>(i / 2000) : 0.0f;
        b->installSample(0, 0, sample);
        b->setParam(params::ParamId::PlaybackLoop, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}), 1.0f);
    }
    void note()
    {
        engine::notes::LiveNote n;
        n.velocity = 127;
        b->postNote(n);
    }
    float block()
    {
        engine::AudioIO io;
        io.out = out.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        {
            base::rt::ScopedRealtimeThread rt;
            e->process(io);
        }
        float peak = 0.0f;
        for (const float x : bufs[0])
            peak = std::max(peak, std::abs(x));
        return peak;
    }
};
} // namespace

TEST_CASE("UI feed: without an interval every period is a whole snapshot", "[engine][uifeed]")
{
    Rig r(0);
    r.block();
    const auto first = r.e->uiFeed();
    for (int i = 0; i < 10; ++i)
        r.block();
    CHECK(r.e->uiFeed().publishes == first.publishes + 10);
    CHECK(r.e->uiFeed().blocks == first.blocks + 10);
}

TEST_CASE("UI feed: disarming record clears the held note count on the next snapshot", "[engine][uifeed]")
{
    Rig r(0);
    r.b->transport(engine::TransportCmd::Play);
    r.block();
    auto& seq = r.e->sequencer();
    seq.setGateSteps(0, 0, 1.0f);
    seq.setRecordArmed(true);
    r.note();
    r.block();
    REQUIRE(r.e->uiFeed().numHeldNotes == 1);
    seq.setRecordArmed(false);
    r.block();
    CHECK(r.e->uiFeed().numHeldNotes == 0);
}

TEST_CASE("UI feed: with an interval the clock still moves every period", "[engine][uifeed]")
{
    Rig r(kInterval);
    r.clicks();
    r.note();
    REQUIRE(r.b->transport(engine::TransportCmd::Play, 0));
    r.block();
    auto before = r.e->uiFeed();
    REQUIRE(before.playing);
    int whole = 0, moved = 0;
    for (int i = 0; i < 100 * kInterval; ++i)
    {
        r.block();
        const auto now = r.e->uiFeed();
        REQUIRE(now.blocks == before.blocks + 1);
        REQUIRE(now.ppq > before.ppq);
        CHECK(now.publishes - before.publishes <= 1);
        whole += now.publishes != before.publishes ? 1 : 0;
        moved += now.position[0] != before.position[0] ? 1 : 0;
        CHECK(r.e->uiBlocks() == now.blocks);
        CHECK(r.e->uiPlaying() == now.playing);
        before = now;
    }
    CHECK(whole == 100);
    CHECK(moved == 100 * kInterval);  // the playhead of a sounding track
    CHECK(before.position[1] == -1.0f); // and a silent one's
}

TEST_CASE("UI feed: play positions come back after every source was idle", "[engine][uifeed]")
{
    Rig r(kInterval);
    r.clicks();
    for (int i = 0; i < 3 * kInterval; ++i)
        r.block();
    CHECK(r.e->uiFeed().position[0] == -1.0f);
    r.note();
    for (int i = 0; i < 3; ++i)
        r.block();
    CHECK(r.e->uiFeed().position[0] >= 0.0f);
}

TEST_CASE("UI feed: no peak falls between whole snapshots", "[engine][uifeed]")
{
    Rig r(kInterval);
    r.clicks();
    r.note();
    float since = 0.0f, heard = 0.0f, late = 0.0f, missed = 0.0f; // since: after the newest whole snapshot
    int clicks = 0;
    std::uint32_t newest = r.e->uiFeed().publishes, taken = newest;
    for (int period = 1; period <= 6000; ++period)
    {
        since = std::max(since, r.block());
        const auto feed = r.e->uiFeed();
        if (feed.publishes != newest) // whole again, up to and with this block
        {
            newest = feed.publishes;
            heard = std::max(heard, since);
            since = 0.0f;
        }
        if (newest == taken || period % 11 > 4) // a UI frame looks now and then, and takes what is there
            continue;
        taken = newest;
        r.e->peaksTaken(feed);
        const float shown = feed.peak[engine::mix::kMeterMaster][0];
        clicks += heard > 0.1f ? 1 : 0;
        missed = std::max(missed, heard - shown);
        late = std::max(late, shown - heard);
        heard = 0.0f;
    }
    CHECK(clicks > 100);
    CHECK(missed < 1e-4f);
    CHECK(late < 1e-4f);
}

TEST_CASE("UI feed: PLAY and STOP bring a whole snapshot at once", "[engine][uifeed]")
{
    Rig r(kInterval);
    for (int phase = 0; phase < kInterval; ++phase) // wherever in the interval the key is pressed
    {
        CAPTURE(phase);
        for (int i = 0; i < kInterval + 1; ++i)
            r.block();
        for (const auto cmd : {engine::TransportCmd::Play, engine::TransportCmd::Stop})
        {
            const auto before = r.e->uiFeed();
            REQUIRE(r.b->transport(cmd, 0));
            int periods = 0;
            for (; periods < 8 && r.e->uiFeed().playing == before.playing; ++periods)
            {
                const auto last = r.e->uiFeed().publishes;
                r.block();
                if (r.e->uiFeed().playing != before.playing)
                    CHECK(r.e->uiFeed().publishes == last + 1);
            }
            CHECK(periods <= 2);
            r.block();
        }
    }
}
