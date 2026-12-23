// UTILITY's AUTOSAVE (OFF, 1 min, 5 min): what each choice means, with the program's options on top, and what it does
// to the open document's recovery copies, at the start and when it changes.
#include "app/Document.h"
#include "app/SettingsValues.h"
#include "edit/Commands.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace fs = std::filesystem;

namespace
{
constexpr const char* kKey = "settings.autosave";
constexpr float kOff = 0, kOneMinute = 1, kFiveMinutes = 2;

fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / ("autosave-setting-" + name);
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

std::unique_ptr<app::Document> opened(const fs::path& dir)
{
    app::Document::Config c;
    c.dataDir = dir;
    auto d = std::make_unique<app::Document>(std::move(c));
    d->start(0);
    return d;
}

void setTempo(app::Document& d, double bpm)
{
    d.bus().execute(std::make_unique<edit::SetParam>(params::ParamId::ProjectTempo, base::Scope::project(), bpm));
}

// How long after an edit the copy starts, looking every second for ten minutes. -1 = never.
int secondsUntilCopy(app::Document& d, const app::AutosaveChoice& choice)
{
    d.setAutosave(choice);
    setTempo(d, d.bus().project().settings.tempo == 101 ? 102 : 101);
    for (int s = 0; s <= 600; ++s)
    {
        d.frame(s * 1000.0, false);
        if (d.snapshotPending())
            return s;
    }
    return -1;
}
} // namespace

TEST_CASE("AUTOSAVE: each choice, saved for the next start", "[app][settings][autosave]")
{
    const auto file = scratch("choice") / "settings.txt";
    app::SettingsValues settings(file);
    const auto* column = settings.spec(kKey);
    REQUIRE(column != nullptr);
    CHECK(app::autosaveChoice(&settings).on); // 1 min unless one is saved
    CHECK(app::autosaveChoice(&settings).idleMs == 60'000);
    CHECK(app::autosaveChoice(nullptr).on);
    CHECK(app::autosaveChoice(nullptr).idleMs == 60'000);

    struct Row
    {
        float value;
        std::string_view label;
        bool on;
        double idleMs;
    };
    for (const auto& row : {Row {kFiveMinutes, "5 min", true, 300'000}, Row {kOneMinute, "1 min", true, 60'000},
                            Row {kOff, "OFF", false, 60'000}})
    {
        CAPTURE(row.label);
        char text[32] {};
        column->formatValue(row.value, text, sizeof text);
        CHECK(std::string_view(text) == row.label);
        const auto before = settings.revision();
        settings.set(kKey, 0, row.value);
        CHECK(settings.revision() != before); // what the UI loop watches
        const app::SettingsValues reloaded(file);
        for (const app::SettingsValues* s : {&std::as_const(settings), &reloaded})
        {
            const auto choice = app::autosaveChoice(s);
            CHECK(choice.on == row.on);
            if (row.on)
                CHECK(choice.idleMs == row.idleMs);
        }
    }
}

TEST_CASE("AUTOSAVE: autosave=0 and autosave_interval come on top of the screen's choice", "[app][settings][autosave]")
{
    app::SettingsValues settings;
    for (const float value : {kOff, kOneMinute, kFiveMinutes})
    {
        CAPTURE(value);
        settings.set(kKey, 0, value);
        CHECK_FALSE(app::autosaveChoice(&settings, false).on);
        CHECK_FALSE(app::autosaveChoice(&settings, false, 5'000).on);
        const auto fixed = app::autosaveChoice(&settings, true, 5'000);
        CHECK(fixed.on == (value != kOff)); // OFF counts, the minutes do not
        CHECK(fixed.idleMs == 5'000);
    }
}

TEST_CASE("AUTOSAVE: the recovery copy follows the choice", "[app][document][autosave]")
{
    app::SettingsValues settings;
    const auto seconds = [&](float value) {
        settings.set(kKey, 0, value);
        const auto d = opened(scratch("wait"));
        const int s = secondsUntilCopy(*d, app::autosaveChoice(&settings));
        d->shutdown();
        return s;
    };
    CHECK(seconds(kOneMinute) == 60);
    CHECK(seconds(kFiveMinutes) == 300);
    CHECK(seconds(kOff) == -1);
}

TEST_CASE("AUTOSAVE: a change counts at once, and OFF still keeps the unsaved changes when leaving",
          "[app][document][autosave]")
{
    {
        const auto d = opened(scratch("change"));
        CHECK(secondsUntilCopy(*d, {.on = false}) == -1);
        CHECK(d->describe().find("autosave off") != std::string::npos);
        d->setAutosave({.on = true, .idleMs = 300'000}); // the edit has waited ten minutes
        CHECK(d->describe().find("autosave after 300 s") != std::string::npos);
        d->frame(601'000, false);
        CHECK(d->snapshotPending());
        d->shutdown();
    }
    {
        const auto d = opened(scratch("change"));
        const auto copy = d->autosaveCopy();
        CHECK(secondsUntilCopy(*d, {.on = false}) == -1);
        CHECK_FALSE(fs::exists(copy));
        d->shutdown();
        CHECK(fs::exists(copy));
    }
}

TEST_CASE("AUTOSAVE: turned off, a copy with nothing unsaved left in it still goes", "[app][document][autosave]")
{
    const auto dir = scratch("undone");
    const auto d = opened(dir);
    setTempo(*d, 140);
    REQUIRE(d->save().ok());
    const auto copy = d->autosaveCopy();
    CHECK(secondsUntilCopy(*d, {.on = true, .idleMs = 60'000}) == 60);
    while (d->snapshotPending())
        d->frame(61'000, false);
    REQUIRE(fs::exists(copy));

    d->setAutosave({.on = false});
    setTempo(*d, 90); // newer than the copy: with AUTOSAVE off it stays as it is
    d->frame(700'000, false);
    d->frame(1'400'000, false);
    CHECK_FALSE(d->snapshotPending());
    CHECK(fs::exists(copy));
    while (d->bus().dirty() && d->bus().undo())
        d->bus().flush();
    REQUIRE_FALSE(d->bus().dirty());
    d->frame(1'401'000, false);
    CHECK_FALSE(fs::exists(copy)); // a crash now must not bring back the undone changes
    d->shutdown();
}
