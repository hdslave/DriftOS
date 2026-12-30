// app::RamReadout (UTILITY › RAM USAGE): the share of the memory in use into the status row's readout while the setting
// is ON, every 2 s, "N/A" where the system does not tell, a warning when little is left, nothing read or shown while
// OFF. The System area runs it once per UI frame (app/views/SystemArea).
#include "app/RamReadout.h"
#include "app/SettingsValues.h"
#include "gui/core/UiState.h"

#include <catch_amalgamated.hpp>

namespace
{
constexpr std::uint64_t kMB = 1u << 20;
app::RamReadout::Reading reading;
int reads = 0;
app::RamReadout::Reading fake()
{
    ++reads;
    return reading;
}
} // namespace

TEST_CASE("ram readout: OFF reads nothing; ON shows the memory in use every 2 s")
{
    constexpr double every = app::RamReadout::kReadEveryMs;
    reads = 0;
    reading = {1000 * kMB, 706 * kMB};
    app::RamReadout r(&fake);
    gui::UiState st;
    for (double t = 0; t < 10000; t += 16)
        r.frame(t, false, st);
    CHECK(reads == 0);
    CHECK(st.ram.view().empty());

    r.frame(10000, true, st); // switched ON: read at once
    CHECK(reads == 1);
    CHECK(st.ram.view() == "29%"); // 29.4: whole percent, rounded
    CHECK_FALSE(st.ramHigh);
    reading.available = 370 * kMB;
    r.frame(10000 + every - 16, true, st);
    CHECK(reads == 1); // not yet due
    CHECK(st.ram.view() == "29%");
    r.frame(10000 + every, true, st);
    CHECK(reads == 2);
    CHECK(st.ram.view() == "63%");

    r.frame(20000, false, st); // switched OFF: cleared at once, no read
    CHECK(st.ram.view().empty());
    CHECK(reads == 2);
    r.frame(20016, true, st); // and ON again: read at once
    CHECK(reads == 3);
    CHECK(st.ram.view() == "63%");
}

TEST_CASE("ram readout: warns from 90 %, and says N/A where the system does not tell")
{
    app::RamReadout r(&fake);
    gui::UiState st;
    double now = 0;
    const auto show = [&](std::uint64_t total, std::uint64_t available) {
        reading = {total * kMB, available * kMB};
        r.frame(now, true, st);
        now += app::RamReadout::kReadEveryMs;
        return st.ram.view();
    };
    CHECK(show(1000, 110) == "89%");
    CHECK_FALSE(st.ramHigh);
    CHECK(show(1000, 100) == "90%");
    CHECK(st.ramHigh);
    CHECK(show(1000, 1) == "100%");
    CHECK(st.ramHigh);
    CHECK(show(1000, 0) == "N/A");
    CHECK_FALSE(st.ramHigh);
    CHECK(show(0, 500) == "N/A");
    CHECK(show(1000, 1200) == "0%"); // never below nothing
    show(1000, 50);
    CHECK(st.ramHigh);
    r.frame(now, false, st); // OFF takes the warning along
    CHECK_FALSE(st.ramHigh);
}

TEST_CASE("ram readout: RAM USAGE is a setting of its own, OFF by default")
{
    app::SettingsValues settings;
    REQUIRE(settings.spec("ui.showRam") != nullptr);
    CHECK(settings.get("ui.showRam", 0) == 0.0f);
}

#if defined(__linux__)
TEST_CASE("ram readout: this machine tells how much memory it has and what is left")
{
    const auto now = app::RamReadout::system();
    CHECK(now.total >= 64 * kMB);
    CHECK(now.available > 0);
    CHECK(now.available <= now.total);
}
#endif
