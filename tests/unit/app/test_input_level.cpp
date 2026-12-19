// SAMPLING's INPUT meter (gui/screens/sampling/SamplingParts.h, InputLevel): every block's peak since the frame before,
// a fall of 20 dB/s, OVER for 2 s, and nothing from a time when nobody looked.
#include "base/rt/CaptureHub.h"
#include "gui/screens/sampling/SamplingParts.h"

#include <catch_amalgamated.hpp>

#include <memory>

TEST_CASE("input level: the loudest block since the frame before, and only what came while the page looked",
          "[gui][sampling]")
{
    const auto hub = std::make_unique<base::capture::CaptureHub>();
    auto& s = hub->status;
    gui::screens::sampling::InputLevel in;
    s.addPeaks(1.0f, 1.0f); // before the page opened, and clipped
    s.clips.store(3);
    double now = 5000;
    in.update(hub.get(), now);
    CHECK(in.db[0] == -120.0f);
    CHECK_FALSE(in.clipped(now));

    s.addPeaks(0.1f, 0.0f);
    s.addPeaks(0.5f, 0.25f);
    s.addPeaks(0.01f, 0.01f);
    in.update(hub.get(), now += 16);
    CHECK(in.db[0] == Catch::Approx(-6.02).margin(0.01));
    CHECK(in.db[1] == Catch::Approx(-12.04).margin(0.01));
    CHECK_FALSE(in.clipped(now));
    in.update(hub.get(), now += 100); // nothing came: 20 dB/s
    CHECK(in.db[0] == Catch::Approx(-8.02).margin(0.01));

    s.clips.store(4);
    in.update(hub.get(), now += 16);
    CHECK(in.clipped(now));
    CHECK(in.clipped(now + 1900));
    CHECK_FALSE(in.clipped(now + 2100));

    // The screen was dark for a while: what came then does not show, what comes now does.
    s.addPeaks(1.0f, 1.0f);
    s.clips.store(9);
    in.update(hub.get(), now += 60000);
    CHECK(in.db[0] == -120.0f);
    CHECK_FALSE(in.clipped(now));
    s.addPeaks(0.5f, 0.5f);
    in.update(hub.get(), now += 16);
    CHECK(in.db[0] == Catch::Approx(-6.02).margin(0.01));
}
