// The effect icon family (gui/widgets/EffectIcon.h): resources/icons/fx/<id>.svg are exactly the drawn icons
// (effectIconSvg), the SP-16 APP effects have drawings of their own and an effect without one gets EXT.
#include "gui/widgets/EffectIcon.h"

#include <catch_amalgamated.hpp>

#include <fstream>
#include <iterator>
#include <string>

TEST_CASE("gui.icons: resources/icons/fx/<id>.svg are exactly the drawn icons", "[gui][icons]")
{
    for (const auto& icon : gui::effectIcons())
    {
        INFO(icon.id);
        std::ifstream f(std::string(APP_SOURCE_DIR) + "/resources/icons/fx/" + std::string(icon.id) + ".svg",
                        std::ios::binary);
        REQUIRE(f.good());
        const std::string file((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        CHECK(file == gui::effectIconSvg(icon));
    }
}

TEST_CASE("gui.icons: the SP-16 APP effects have their own drawings; others get EXT", "[gui][icons]")
{
    for (const auto id : {"ringmod", "tremolo", "autopan", "autowah", "limiter", "channeleq", "transient", "tapeecho", "parameq",
                          "platereverb"})
    {
        INFO(id);
        REQUIRE(gui::findEffectIcon(id) != nullptr);
        CHECK(gui::iconIdFor(id) == id);
    }
    CHECK(gui::iconIdFor("roll") == "ext"); // an extension without a drawing
    CHECK(gui::iconIdFor("") == "none");
}
