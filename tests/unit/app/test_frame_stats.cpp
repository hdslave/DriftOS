// The frame diagnostics (app/FrameStats, audio_diagnostics=1): FrameHistogram's bins and percentiles, FrameStats'
// frame kinds, late frames and upload sums, its summary lines, and GuiHost feeding it: nothing unless asked, one sample
// per drawn frame, an interval only between consecutive drawn ticks, the GLES2 backend's uploads passed through.
#include "app/FrameStats.h"
#include "app/GuiHost.h"

#include "edit/CommandBus.h"
#include "gui/core/Shell.h"
#include "model/Project.h"
#include "platform/shared/display/MemorySurface.h"
#include "unit/gui/FakeGles.h"

#include <catch_amalgamated.hpp>

#include <string>

namespace
{
constexpr std::int64_t kUs = 1000, kMs = 1000 * kUs;

gui::FrameTiming timing(long damaged, double rasterMs = 1.0, double presentMs = 0.5)
{
    gui::FrameTiming t;
    t.damagedPixels = damaged;
    t.rasterMs = rasterMs;
    t.presentMs = presentMs;
    return t;
}

app::FrameSample sample(std::int64_t intervalNs, std::int64_t buildNs = 2 * kMs, std::int64_t totalNs = 4 * kMs)
{
    app::FrameSample s;
    s.intervalNs = intervalNs;
    s.buildNs = buildNs;
    s.totalNs = totalNs;
    s.screenPixels = 800L * 480;
    return s;
}

bool contains(const std::string& line, std::string_view part)
{
    return line.find(part) != std::string::npos;
}
} // namespace

TEST_CASE("FrameHistogram: 100 us bins, percentiles at the bin's upper edge, the maximum kept", "[frame-stats]")
{
    app::FrameHistogram h;
    CHECK(h.percentileUs(500) == 0);
    for (int i = 0; i < 98; ++i)
        h.add(1234 * kUs); // bin 12: 1200..1299 us
    h.add(16'700 * kUs);
    h.add(90 * kMs); // beyond 51.2 ms: the last bin
    CHECK(h.count() == 100);
    CHECK(h.maxUs() == 90'000);
    CHECK(h.percentileUs(500) == 1299);
    CHECK(h.percentileUs(980) == 1299);
    CHECK(h.percentileUs(990) == 16'799);
    CHECK(h.percentileUs(999) == 90'000);
    app::FrameHistogram one;
    one.add(250 * kUs);
    CHECK(one.percentileUs(500) == 250); // never above the maximum
    one.add(-5); // a negative time counts as 0
    CHECK(one.count() == 2);
    CHECK(one.percentileUs(500) == 99);
}

TEST_CASE("FrameStats: frame kinds, late frames and skipped refreshes", "[frame-stats]")
{
    app::FrameStats s(60.0);
    CHECK(s.periodNs() == 16'666'667);
    s.add(sample(-1), timing(800L * 480)); // the first frame of a run: no interval
    s.add(sample(16'700 * kUs), timing(1000));
    s.add(sample(25 * kMs), timing(0)); // 1.5 periods: not late
    s.add(sample(25'001 * kUs), timing(800L * 480));
    s.add(sample(50 * kMs), timing(-1)); // 3 periods: two refreshes missed
    CHECK(s.drawn() == 5);
    CHECK(s.full() == 2);
    CHECK(s.partial() == 1);
    CHECK(s.unchanged() == 1);
    CHECK(s.unknown() == 1); // -1: the renderer gave no redraw area
    CHECK(s.interval().count() == 4);
    CHECK(s.late() == 2);
    CHECK(s.skippedRefreshes() == 1 + 2);
    CHECK(s.build().count() == 5);
    CHECK(s.raster().percentileUs(500) == 1000);
    CHECK(s.present().count() == 4); // the unchanged frame presented nothing: its 0 stays out
    CHECK(s.present().maxUs() == 500);
    CHECK(s.total().maxUs() == 4000);
}

TEST_CASE("FrameStats: texture and vertex bytes, their frames, maxima and reallocations", "[frame-stats]")
{
    app::FrameStats s;
    auto t = timing(1000);
    t.textureBytes = 4000;
    t.textureAllocs = 1;
    t.vertexBytes = 960;
    s.add(sample(-1), t);
    t.textureBytes = 0;
    t.textureAllocs = 0;
    t.vertexBytes = 192;
    s.add(sample(-1), t);
    t.textureBytes = 800;
    s.add(sample(-1), t);
    CHECK(s.textureFrames() == 2);
    CHECK(s.textureBytes() == 4800);
    CHECK(s.textureBytesMax() == 4000);
    CHECK(s.textureAllocs() == 1);
    CHECK(s.vertexBytes() == 960 + 192 + 192);
    CHECK(s.vertexBytesMax() == 960);
}

TEST_CASE("FrameStats: the summary lines, in the dsp lines' form", "[frame-stats]")
{
    app::FrameStats s;
    CHECK(s.summary("gles2").empty());
    auto t = timing(800L * 480, 3.0, 12.0);
    t.textureBytes = 1000;
    t.vertexBytes = 4800;
    s.add(sample(-1), t);
    t.textureBytes = 0; // the mean counts only frames that uploaded
    s.add(sample(33'400 * kUs), t);
    const auto lines = s.summary("gles2");
    REQUIRE(lines.size() == 7);
    CHECK(lines[0] ==
          "frames: renderer=gles2 drawn=2 unchanged=0 partial=0 full=2 unknown=0 late=1 skipped_refreshes=1 "
          "period_us=16666");
    CHECK(lines[1] == "frame interval: n=1 p50_us=33400 p99_us=33400 p999_us=33400 max_us=33400");
    CHECK(contains(lines[2], "frame build: n=2 p50_us=2000 "));
    CHECK(contains(lines[3], "frame raster: n=2 p50_us=3000 "));
    CHECK(contains(lines[4], "frame present: n=2 p50_us=12000 "));
    CHECK(contains(lines[5], "frame total: n=2 p50_us=4000 "));
    CHECK(lines[6] == "frame upload: texture_frames=1 texture_bytes_mean=1000 texture_bytes_max=1000 texture_allocs=0 "
                      "vertex_bytes_mean=4800 vertex_bytes_max=4800");
}

TEST_CASE("FrameStats: the summary keeps all seven lines after one frame", "[frame-stats]")
{
    app::FrameStats s;
    s.add(sample(-1), timing(0)); // no interval yet, and nothing presented
    const auto lines = s.summary("soft");
    REQUIRE(lines.size() == 7);
    CHECK(lines[1] == "frame interval: n=0 p50_us=0 p99_us=0 p999_us=0 max_us=0");
    CHECK(lines[4] == "frame present: n=0 p50_us=0 p99_us=0 p999_us=0 max_us=0");
}

TEST_CASE("GuiHost: frame diagnostics stay off unless asked", "[frame-stats]")
{
    edit::CommandBus bus;
    app::GuiHost host {bus, nullptr, APP_SOURCE_DIR "/resources/atlas"};
    platform::shared::MemorySurface surface({800, 480});
    REQUIRE(host.frame(surface, 1000));
    CHECK(host.frameStats() == nullptr);
    host.reportFrameStats(); // nothing to report
    host.setFrameDiagnostics(true);
    REQUIRE(host.frameStats() != nullptr);
    host.setFrameDiagnostics(false);
    CHECK(host.frameStats() == nullptr);
}

TEST_CASE("GuiHost: a frame sample per drawn frame, an interval only after a drawn tick", "[frame-stats]")
{
    edit::CommandBus bus;
    app::GuiHost host {bus, nullptr, APP_SOURCE_DIR "/resources/atlas"};
    host.setFrameDiagnostics(true);
    platform::shared::MemorySurface surface({800, 480});
    const auto& stats = *host.frameStats();

    REQUIRE(host.frame(surface, 1000));
    CHECK(stats.drawn() == 1);
    CHECK(stats.interval().count() == 0);
    REQUIRE_FALSE(host.frame(surface, 2000)); // nothing changed: no sample
    CHECK(stats.drawn() == 1);

    REQUIRE(host.shell().open("mixer"));
    REQUIRE(host.frame(surface, 2016.7)); // drawn, but the tick before did not draw: no interval
    CHECK(stats.drawn() == 2);
    CHECK(stats.interval().count() == 0);

    REQUIRE(host.shell().open("utility"));
    REQUIRE(host.frame(surface, 2033.4)); // two drawn ticks in a row: 16.7 ms
    CHECK(stats.interval().count() == 1);
    CHECK(stats.interval().maxUs() == 16'700);
    REQUIRE(host.shell().open("home"));
    REQUIRE(host.frame(surface, 2083.4)); // three periods: late, two refreshes skipped
    CHECK(stats.interval().count() == 2);
    CHECK(stats.late() == 1);
    CHECK(stats.skippedRefreshes() == 2);

    CHECK(stats.drawn() == host.framesDrawn());
    CHECK(stats.full() == stats.drawn()); // the soft path redraws in full outside text scrolling
    CHECK(stats.build().count() == stats.drawn());
    CHECK(stats.total().count() == stats.drawn());
    CHECK(stats.build().maxUs() > 0);                     // the build is timed, not left at 0
    CHECK(stats.total().maxUs() > stats.build().maxUs()); // total = build + raster + present, measured apart
    CHECK(stats.textureBytes() == 0); // software: nothing goes to a GPU
    CHECK(stats.vertexBytes() == 0);
    const auto lines = stats.summary("soft");
    REQUIRE_FALSE(lines.empty());
    CHECK(contains(lines[0], "renderer=soft drawn=4 "));
    host.reportFrameStats();
}

TEST_CASE("GuiHost: frame diagnostics on the GLES2 backend count its uploads", "[frame-stats]")
{
    edit::CommandBus bus;
    fakegles::Surface surface({800, 480}); // before the host: its renderer still uses the surface when the host goes
    app::GuiHost host {bus, nullptr, APP_SOURCE_DIR "/resources/atlas"};
    host.setFrameDiagnostics(true);
    fakegles::record().reset();
    REQUIRE(host.frame(surface, 1000));
    REQUIRE(host.shell().open("mixer"));
    REQUIRE(host.frame(surface, 1016.7));
    const auto& stats = *host.frameStats();
    CHECK(stats.drawn() == 2);
    CHECK(stats.full() + stats.partial() == 2);
    REQUIRE(stats.vertexBytes() > 0);
    CHECK(stats.vertexBytes() == fakegles::record().bufferBytes);
    CHECK(stats.vertexBytesMax() <= stats.vertexBytes());
    CHECK(stats.interval().count() == 1);
}
