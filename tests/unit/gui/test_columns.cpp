// gui/core/Columns: the knob captions the screens show. Every MIDI CC bank names its value knobs the same way,
// "PARAM 1" to "PARAM 6"; CC3 and CC4 read "PARAM1" while CC1 and CC2 read "PARAM 1".
#include "gui/core/Columns.h"

#include <catch_amalgamated.hpp>

#include <string>
#include <string_view>

TEST_CASE("columns: every MIDI CC bank captions its value knobs PARAM 1 to PARAM 6", "[gui][columns]")
{
    for (const int bank : {1, 2, 3, 4})
        for (int n = bank == 1 ? 3 : 1; n <= 6; ++n) // CC1's first two knobs are PITCH BEND and AFTER TOUCH
        {
            const auto key = "midi.cc" + std::to_string(bank) + ".p" + std::to_string(n);
            CAPTURE(key);
            const auto* c = gui::columns::find(key);
            REQUIRE(c != nullptr);
            CHECK(c->label == "PARAM " + std::to_string(n));
        }
    // No caption runs a word into its number ("PARAM1").
    for (const auto& c : gui::columns::all())
    {
        const std::string_view label = c.label;
        CAPTURE(label);
        CHECK_FALSE((label.size() > 5 && label.starts_with("PARAM") && label[5] >= '0' && label[5] <= '9'));
    }
}
