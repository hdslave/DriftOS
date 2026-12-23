// What the XY pad fixture (PadFixture.cpp) got from the host, and how a test drives it. One per instance, read
// through the instance's PAD_EXT_INTROSPECT extension: the fixture is loaded into the test process.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

#define PAD_EXT_INTROSPECT "org.freesp16.test.pad"

struct PadIntrospect
{
    enum Param : int
    {
        X,     // id 1, 0–1, 0.5
        Y,     // id 2, 0–10, 5
        Mode,  // id 3, 0–3 stepped, 0
        Drift, // id 4, 0–1, 0
        kParams
    };
    static constexpr std::uint32_t id(int param) noexcept { return static_cast<std::uint32_t>(param) + 1; }

    std::array<std::atomic<double>, kParams> values {0.5, 5.0, 0.0, 0.0}; // as the plug-in holds them

    // The host's PARAM_VALUEs in the order they came (flushes too): the value and the song position of its block.
    struct Heard
    {
        double value = 0.0, beats = 0.0;
    };
    static constexpr std::size_t kHeard = 8192;
    std::array<std::array<Heard, kHeard>, kParams> heard {};
    std::array<std::atomic<std::size_t>, kParams> count {};
    std::atomic<int> mostInBlock {0};    // the most of them one parameter got in one process()
    std::atomic<int> whileTouched {0};   // those of a parameter whose gesture the plug-in had open
    std::atomic<std::uint64_t> blocks {0};

    // Knobs for the tests.
    std::atomic<bool> loseEnds {false};  // a touch's UP sends no PARAM_GESTURE_END
    std::atomic<bool> echo {false};      // reports every value the host sends
    std::atomic<int> springs {-1};       // a button: this parameter goes back to 0 once the host has set it, and says so
    std::atomic<int> report {-1};        // the next process() sets this parameter to reportValue and reports it
    std::atomic<double> reportValue {0.0};
    std::atomic<std::uint32_t> reportFlags {0}; // CLAP_EVENT_DONT_RECORD …

    void forget() noexcept
    {
        for (auto& c : count)
            c = 0;
        mostInBlock = whileTouched = 0;
    }
};
