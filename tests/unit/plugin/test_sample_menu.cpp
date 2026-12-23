// The host side of org.sixteen.sample-menu/1 (plugin/clap/SampleMenu.h): a request is taken only while the plug-in's
// page offers the menu, one at a time and on the main thread; loaded files reach the plug-in with its own target
// number and its refusal comes back; every request that was taken ends in exactly one closed().
#include "PluginTestUtil.h"
#include "plugin/clap/SampleMenu.h"

#include "fixtures/clap/Screen1Introspect.h"

#include <catch_amalgamated.hpp>

#include <string>
#include <thread>
#include <vector>

using plugintest::Hosted;

namespace
{
Screen1Introspect& info(const plugin::clap::Instance& i)
{
    return *static_cast<Screen1Introspect*>(const_cast<void*>(i.extension(SCREEN1_EXT_INTROSPECT)));
}
} // namespace

TEST_CASE("sample menu: a plug-in's request opens once, its files reach it and it always hears the end",
          "[plugin][sample-menu]")
{
    Hosted h(plugintest::fixture("clap_screen1_fixture.clap"), "test.screen1");
    auto& fx = info(*h.inst);
    fx.reset();
    auto& menu = h.inst->sampleMenu();
    REQUIRE(fx.askMenu != nullptr);

    CHECK_FALSE(fx.askMenu(3, "KICK", nullptr, "wav")); // its page is not shown
    CHECK_FALSE(menu.take());

    menu.offer(true);
    REQUIRE(fx.askMenu(3, "KICK", "/stick/Samples/kick.wav", ".WAV; aif;;"));
    CHECK_FALSE(fx.askMenu(4, "SNARE", nullptr, nullptr)); // one at a time
    CHECK_FALSE(menu.isOpen());
    const auto request = menu.take();
    REQUIRE(request);
    CHECK(request->label == "KICK");
    CHECK(request->current == "/stick/Samples/kick.wav");
    CHECK(request->types == std::vector<std::string> {"wav", "aif"});
    CHECK(menu.isOpen());
    CHECK_FALSE(menu.take());
    CHECK_FALSE(fx.askMenu(4, "SNARE", nullptr, nullptr));

    std::string why = "stale";
    CHECK(menu.load("/stick/Samples/a.wav", why));
    CHECK(why.empty());
    CHECK(fx.menuTarget == 3u);
    CHECK(std::string(fx.menuPath) == "/stick/Samples/a.wav");
    fx.menuRefuses = true;
    CHECK_FALSE(menu.load("/stick/Samples/b.wav", why));
    CHECK(why == "Too long");
    CHECK(fx.menuLoads == 2);

    menu.offer(false); // the page is covered by the menu: the choice goes on
    CHECK(menu.isOpen());
    CHECK(fx.menuCloses == 0);
    menu.close();
    menu.close();
    CHECK(fx.menuCloses == 1);
    CHECK_FALSE(menu.load("/stick/Samples/c.wav", why)); // nothing asked for it
    CHECK(fx.menuLoads == 2);
}

TEST_CASE("sample menu: a request nobody took ends with the page, and one from another thread is refused",
          "[plugin][sample-menu]")
{
    Hosted h(plugintest::fixture("clap_screen1_fixture.clap"), "test.screen1");
    auto& fx = info(*h.inst);
    fx.reset();
    auto& menu = h.inst->sampleMenu();
    menu.offer(true);
    REQUIRE(fx.askMenu(7, nullptr, nullptr, nullptr));
    menu.offer(false);
    CHECK(fx.menuCloses == 1);
    CHECK(fx.menuTarget == 7u);
    CHECK_FALSE(menu.take());

    menu.offer(true);
    bool taken = true;
    std::thread([&] { taken = fx.askMenu(8, nullptr, nullptr, nullptr); }).join();
    CHECK_FALSE(taken);
    CHECK_FALSE(menu.take());

    REQUIRE(fx.askMenu(9, nullptr, nullptr, nullptr));
    const auto request = menu.take();
    REQUIRE(request);
    CHECK(request->label.empty());
    CHECK(request->current.empty());
    CHECK(request->types.empty()); // every type the menu lists
    menu.close();
}

TEST_CASE("sample menu: a request or a plug-in the host does not understand is refused", "[plugin][sample-menu]")
{
    Hosted h(plugintest::fixture("clap_screen1_fixture.clap"), "test.screen1");
    auto& menu = h.inst->sampleMenu();
    menu.offer(true);
    CHECK_FALSE(menu.open(nullptr));
    sixteen_sample_request_t request {sizeof(sixteen_sample_request_t), SIXTEEN_SAMPLE_MENU_VERSION, 1, nullptr,
                                      nullptr, nullptr};
    request.struct_size = sizeof(request) - 1;
    CHECK_FALSE(menu.open(&request));
    request.struct_size = sizeof(request);
    request.version = 0;
    CHECK_FALSE(menu.open(&request));
    request.version = SIXTEEN_SAMPLE_MENU_VERSION + 1; // a later one keeps these fields
    CHECK(menu.open(&request));

    Hosted plain(plugintest::behaviourFixture(), "test.synth.clap"); // no plug-in side: nobody to hand a file to
    plain.inst->sampleMenu().offer(true);
    request.version = SIXTEEN_SAMPLE_MENU_VERSION;
    CHECK_FALSE(plain.inst->sampleMenu().open(&request));
}
