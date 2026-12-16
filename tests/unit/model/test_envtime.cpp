// Amp-envelope time map, storage and sync lengths (ENV-001/002/003/011).
#include "model/EnvTime.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <string>

using namespace model::ampenv;

TEST_CASE("ampenv.time: index 0 / 64 / 127 give 0 s, 132.1 ms and the stage maxima", "[ampenv]")
{
    CHECK(envSeconds(EnvStage::Attack, 0, false, 120) == 0.0f);
    CHECK(envSeconds(EnvStage::Attack, 64, false, 120) == Catch::Approx(0.1321).margin(0.00005));
    CHECK(envSeconds(EnvStage::Attack, 1, false, 120) == Catch::Approx(0.0005 * std::pow(64000.0, 1.0 / 127)));
    CHECK(envSeconds(EnvStage::Attack, 127, false, 120) == Catch::Approx(32.0).epsilon(1e-6));
    CHECK(envSeconds(EnvStage::Hold, 0, false, 120) == 0.0f);
    CHECK(envSeconds(EnvStage::Hold, 127, false, 120) == Catch::Approx(10.0).epsilon(1e-6));
    CHECK(envSeconds(EnvStage::Release, 0, false, 120) == 0.0f);
    CHECK(envSeconds(EnvStage::Release, 127, false, 120) == Catch::Approx(20.0).epsilon(1e-6));
    // exponential map: equal index steps are equal ratios
    for (auto s : {EnvStage::Attack, EnvStage::Hold, EnvStage::Release})
        for (int i = 2; i <= 127; ++i)
        {
            const double r = envSecondsExact(s, static_cast<std::uint8_t>(i), false, 120) /
                             envSecondsExact(s, static_cast<std::uint8_t>(i - 1), false, 120);
            CHECK(r == Catch::Approx(envSecondsExact(s, 2, false, 120) / envSecondsExact(s, 1, false, 120)));
        }
}

TEST_CASE("ampenv.time: HOLD and RELEASE have INFINITY at 128, ATTACK clamps to 127", "[ampenv]")
{
    CHECK(std::isinf(envSeconds(EnvStage::Hold, kInfinityIndex, false, 120)));
    CHECK(std::isinf(envSeconds(EnvStage::Release, kInfinityIndex, true, 120)));
    CHECK(envSeconds(EnvStage::Attack, kInfinityIndex, false, 120) == envSeconds(EnvStage::Attack, 127, false, 120));
    CHECK(clampIndex(EnvStage::Attack, 200.0f) == 127);
    CHECK(clampIndex(EnvStage::Hold, 200.0f) == 128);
    CHECK(clampIndex(EnvStage::Release, 127.6f) == 128);
    CHECK(clampIndex(EnvStage::Release, -3.0f) == 0);
    CHECK(clampIndex(EnvStage::Hold, std::nanf("")) == 0);
    CHECK(clampIndex(EnvStage::Attack, 63.5f) == 64);
}

TEST_CASE("ampenv.storage: the model's 0–1 values; INFINITY is exactly 1.0 (ENV-001/002)", "[ampenv]")
{
    // Hold and release: index / 128, finite values below 1.0.
    for (const auto s : {EnvStage::Hold, EnvStage::Release})
    {
        CHECK(storedFromIndex(s, 0) == 0.0);
        CHECK(storedFromIndex(s, 64) == 0.5);
        CHECK(storedFromIndex(s, 127) < 1.0);
        CHECK(storedFromIndex(s, kInfinityIndex) == 1.0);
        for (int i = 0; i <= 128; ++i)
            CHECK(indexFromStored(s, storedFromIndex(s, static_cast<std::uint8_t>(i))) == i);
        CHECK(indexFromStored(s, 1.5) == 128);
        CHECK(indexFromStored(s, 0.9999) == 127); // a finite stored value never reads back as INFINITY
        CHECK(indexFromStored(s, -0.1) == 0);
        CHECK(indexFromStored(s, std::nan("")) == 0);
    }
    // Attack: index / 127 (no INFINITY), as the catalogue's modelScale.
    CHECK(storedFromIndex(EnvStage::Attack, 127) == 1.0);
    CHECK(storedFromIndex(EnvStage::Attack, kInfinityIndex) == 1.0);
    for (int i = 0; i <= 127; ++i)
        CHECK(indexFromStored(EnvStage::Attack, storedFromIndex(EnvStage::Attack, static_cast<std::uint8_t>(i))) == i);
    CHECK(indexFromStored(EnvStage::Attack, 1.5) == 127);
}

TEST_CASE("ampenv.sync: 16 musical lengths follow the tempo (ENV-003)", "[ampenv]")
{
    CHECK(syncStep(0) == 0);
    CHECK(syncStep(127) == 15);
    CHECK(syncStep(72) == 9);
    CHECK(std::string(syncLabel(9)) == "1/4");
    CHECK(std::string(syncLabel(15)) == "4 BAR");
    CHECK(envSeconds(EnvStage::Attack, 72, true, 120.0) == Catch::Approx(0.5));   // 1/4 at 120 bpm
    CHECK(envSeconds(EnvStage::Release, 127, true, 60.0) == Catch::Approx(16.0)); // 4 bars at 60 bpm
    CHECK(envSeconds(EnvStage::Hold, 0, true, 120.0) == Catch::Approx(0.03125));  // 1/64
    for (int s = 1; s < kSyncSteps; ++s)
        CHECK(syncBeats(s) > syncBeats(s - 1));
    CHECK(envSeconds(EnvStage::Attack, 72, true, 5.0) == envSeconds(EnvStage::Attack, 72, true, 20.0)); // clamped
}

TEST_CASE("ampenv.format: captions of the stage values", "[ampenv]")
{
    char buf[16];
    auto f = [&](EnvStage s, int i, bool sync = false)
    {
        const int n = formatEnvTime(s, static_cast<std::uint8_t>(i), sync, buf, sizeof buf);
        return std::string(buf, static_cast<std::size_t>(n));
    };
    CHECK(f(EnvStage::Attack, 0) == "0 ms");
    CHECK(f(EnvStage::Attack, 1) == "0.5 ms");
    CHECK(f(EnvStage::Attack, 64) == "132 ms");
    CHECK(f(EnvStage::Attack, 127) == "32.0 s");
    CHECK(f(EnvStage::Hold, 128) == "INF");
    CHECK(f(EnvStage::Release, 127) == "20.0 s");
    CHECK(f(EnvStage::Release, 72, true) == "1/4");
}

TEST_CASE("ampenv.format: a stock-timing SYNC length in 1/16 steps, as stock 1.60 shows it", "[ampenv]")
{
    // Read off stock 1.60's AMP ENVELOPE strip (emulator, 120 BPM, SYNC on, 2026-12-15).
    struct Seen
    {
        EnvStage stage;
        int index;
        const char* text;
    };
    constexpr Seen kSeen[] = {
        {EnvStage::Attack, 2, "0.1"},   {EnvStage::Attack, 20, "1"},    {EnvStage::Attack, 25, "1.5"},
        {EnvStage::Attack, 92, "16"},   {EnvStage::Attack, 96, "18"},   {EnvStage::Attack, 97, "18.5"},
        {EnvStage::Attack, 98, "19"},   {EnvStage::Attack, 100, "21"},  {EnvStage::Attack, 105, "26"},
        {EnvStage::Attack, 111, "32"},  {EnvStage::Attack, 112, "34"},  {EnvStage::Attack, 119, "48"},
        {EnvStage::Attack, 126, "62"},  {EnvStage::Attack, 127, "64"},  {EnvStage::Hold, 3, "0.15"},
        {EnvStage::Hold, 5, "0.25"},    {EnvStage::Hold, 30, "2"},      {EnvStage::Hold, 45, "5"},
        {EnvStage::Hold, 93, "16.5"},   {EnvStage::Hold, 95, "17.5"},   {EnvStage::Hold, 110, "32"},
        {EnvStage::Release, 1, "0.05"}, {EnvStage::Release, 10, "0.5"}, {EnvStage::Release, 33, "2.6"},
        {EnvStage::Release, 60, "8"},   {EnvStage::Release, 75, "11.75"}, {EnvStage::Release, 111, "34"},
        {EnvStage::Release, 112, "36"}, {EnvStage::Release, 126, "64"},
    };
    char buf[16];
    for (const double bpm : {120.0, 87.0}) // steps: the same at any tempo
        for (const auto& s : kSeen)
        {
            INFO("stage " << static_cast<int>(s.stage) << " index " << s.index << " bpm " << bpm);
            const int n = formatEnvTime(s.stage, static_cast<std::uint8_t>(s.index), true, buf, sizeof buf, true, bpm);
            CHECK(std::string(buf, static_cast<std::size_t>(n)) == s.text);
        }
    CHECK(formatEnvTime(EnvStage::Hold, 128, true, buf, sizeof buf, true, 120.0) == 3); // INF
    // The attack lengths those steps stand for: 125 ms a step at 120 BPM, twice as long at 60.
    CHECK(envSecondsExact(EnvStage::Attack, 112, true, 120.0, true) == Catch::Approx(4.25));
    CHECK(envSecondsExact(EnvStage::Attack, 97, true, 60.0, true) == Catch::Approx(4.625));
}
