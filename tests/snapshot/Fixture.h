// The v2 side of the snapshot comparison: a Shell with every screen, a table ParamSource over the parameter catalogue
// (catalogue defaults and the default project's pad colours, as v1's fixture read its ParamRegistry defaults) and v1's
// demo tracks (v1 tests/snapshot/frame/Fixture.h homeTracks), settled with two frames one second apart as v1's capture
// did. The reference frames use DARK, so the fixture selects DARK unless a test asks for the app's default.
#pragma once

#include "gui/core/Columns.h"
#include "gui/core/Shell.h"
#include "gui/render/Damage.h"
#include "gui/render/GlyphAtlas.h"
#include "gui/screens/Screens.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "params/Params.h"
#include "snapshot/Snapshot.h"
#include "snapshot/TextAudit.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cstdio>
#include <cstdlib>

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>

namespace snapshot
{
// Values by (key, scope); unset values read the catalogue default, or for the UTILITY settings (keys outside the
// catalogue, gui/screens/utility/SettingsColumns.h) the setting's default.
class TableSource final : public gui::ParamSource
{
public:
    // PLAYBACK's GRID SNAP and the wave screens' ZERO SNAP: session values of the app's track area
    // (app/views/track/TrackMisc.cpp), not catalogue rows or settings; kept here like the app's (GRID SNAP per scope,
    // ZERO SNAP one for them all; OFF here unless a test sets it).
    static constexpr std::string_view kGridSnap = "playback.gridSnap", kZeroSnap = "wave.zeroSnap";
    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        if (key == kZeroSnap)
        {
            static const gui::ColumnSpec column {.label = "ZERO SNAP", .kind = gui::ColumnSpec::Kind::Bool};
            return &column;
        }
        if (key == kGridSnap)
        {
            static const gui::ColumnSpec gridSnap {.label = "GRID SNAP", .kind = gui::ColumnSpec::Kind::Bool};
            return &gridSnap;
        }
        if (const auto it = own.find(key); it != own.end())
            return &it->second.column;
        if (const auto* c = gui::columns::find(key))
            return c;
        const auto* s = gui::screens::utility::findSetting(key); // the UTILITY settings (not catalogue parameters)
        return s != nullptr ? &s->column : nullptr;
    }
    float get(std::string_view key, std::uint16_t scope) const override
    {
        if (key == kZeroSnap)
            return zeroSnap ? 1.0f : 0.0f;
        if (key == kGridSnap)
        {
            const auto it = values_.find({std::string(key), scope});
            return it != values_.end() ? it->second : 0.0f;
        }
        if (const auto it = own.find(key); it != own.end())
            return it->second.value;
        const auto* p = params::find(key);
        if (p == nullptr)
        {
            const auto* s = gui::screens::utility::findSetting(key);
            if (s == nullptr)
                return 0;
            if (const auto it = values_.find({std::string(key), scope}); it != values_.end())
                return it->second;
            return s->defaultAt(scope);
        }
        if (const auto it = values_.find({std::string(key), scopeOf(*p, scope)}); it != values_.end())
            return it->second;
        if (key == "track.colour") // the default project's: track t has palette colour t (model::makeDefault)
            return static_cast<float>(scope & (base::kTracks - 1));
        return static_cast<float>(p->defaultValue);
    }
    void set(std::string_view key, std::uint16_t scope, float v) override
    {
        if (key == kZeroSnap)
            zeroSnap = v >= 0.5f;
        else if (key == kGridSnap)
            values_[{std::string(key), scope}] = v >= 0.5f ? 1.0f : 0.0f;
        else if (const auto it = own.find(key); it != own.end())
            it->second.value = it->second.column.clamp(v), it->second.scope = scope;
        else if (const auto* p = params::find(key))
            values_[{std::string(key), scopeOf(*p, scope)}] = static_cast<float>(p->clamp(static_cast<double>(v)));
        else if (const auto* s = gui::screens::utility::findSetting(key))
            values_[{std::string(key), scope}] = s->column.clamp(v);
    }
    // Values the app's own parts make (an XY pad's): a test gives their columns, one value for every scope, and reads
    // the scope the last one was set at.
    struct Own
    {
        gui::ColumnSpec column;
        float value = 0;
        std::uint16_t scope = 0;
    };
    std::map<std::string, Own, std::less<>> own;
    // The engine's live values a test sets (ParamSource::liveOf, by key and exact scope); none by default.
    bool liveOf(std::string_view key, std::uint16_t scope, float& v) const override
    {
        const auto it = live.find({std::string(key), scope});
        if (it == live.end())
            return false;
        v = it->second;
        return true;
    }
    // liveChanges moves every key's serial; liveChangesOf[key] that key's alone at every scope; liveChangesAt[{key,
    // scope}] that key's at one scope (and, as in the app, the key's and the whole one).
    std::uint32_t liveSerial() const override
    {
        std::uint32_t sum = liveChanges;
        for (const auto& [key, n] : liveChangesOf)
            sum += n;
        for (const auto& [at, n] : liveChangesAt)
            sum += n;
        return sum;
    }
    std::uint32_t liveSerialOf(std::string_view key) const override
    {
        const auto it = liveChangesOf.find(key);
        std::uint32_t sum = liveChanges + (it != liveChangesOf.end() ? it->second : 0u);
        for (const auto& [at, n] : liveChangesAt)
            if (at.first == key)
                sum += n;
        return sum;
    }
    std::uint32_t liveSerialAt(std::string_view key, std::uint16_t scope) const override
    {
        const auto of = liveChangesOf.find(key);
        const auto at = liveChangesAt.find({std::string(key), scope});
        return liveChanges + (of != liveChangesOf.end() ? of->second : 0u) +
               (at != liveChangesAt.end() ? at->second : 0u);
    }
    // The recorded lanes a test sets (ParamSource::motionLane, by key at every scope: the lane index, an ON mark); none
    // by default.
    int motionLane(std::string_view key, std::uint16_t, int& mark) const override
    {
        const auto it = motionLanes.find(key);
        if (it == motionLanes.end())
            return -1;
        mark = 1;
        return it->second;
    }
    // A stock-format project's envelope timing (ParamSource::stockEnvelopeTiming); off by default.
    bool stockEnvelopeTiming(std::uint16_t) const noexcept override { return stockTiming; }
    bool stockTiming = false;
    bool zeroSnap = false;
    std::map<std::string, int, std::less<>> motionLanes;
    std::map<std::pair<std::string, std::uint16_t>, float> live;
    std::uint32_t liveChanges = 0;
    std::map<std::string, std::uint32_t, std::less<>> liveChangesOf;
    std::map<std::pair<std::string, std::uint16_t>, std::uint32_t> liveChangesAt;

private:
    static std::uint16_t scopeOf(const params::ParamSpec& p, std::uint16_t scope) noexcept
    {
        switch (p.scope)
        {
        case params::ParamScope::Track:
            return scope;
        case params::ParamScope::Project:
            return 0;
        default:
            return static_cast<std::uint16_t>(scope & 0xf0); // the scene bits
        }
    }
    std::map<std::pair<std::string, std::uint16_t>, float> values_;
};

inline void homeTracks(gui::UiState& s)
{
    struct T
    {
        int n;
        std::string_view type, name, stretch, loop;
    };
    static constexpr T tracks[] = {{1, "SMPL", "Kick_01", "OFF", "\xE2\x86\x92"},
                                   {2, "SMPL", "Snare_01", "OFF", "\xE2\x86\x92"},
                                   {3, "SMPL", "Hat_Closed_01", "OFF", "\xE2\x86\x92"},
                                   {5, "SMPL", "Beat_120bpm_2bar", "M.TMP", "\xE2\x9F\xB2"},
                                   {6, "SMPL", "Bass_120bpm_2bar", "M.TMP", "\xE2\x9F\xB2"},
                                   {10, "MIDI", "MIDI CH.10", "", ""},
                                   {11, "THRU", "SOURCE \xC2\xB7 LINE IN", "", ""}};
    for (const auto& t : tracks)
    {
        auto& x = s.tracks[static_cast<std::size_t>(t.n - 1)];
        x.hasContent = true;
        x.typeBadge = t.type;
        x.name = t.name;
        x.stretchBadge = t.stretch;
        x.loopGlyph = t.loop;
        x.levelDb = t.n == 1 || t.n == 5 ? -25.0f : -120.0f;
    }
}

// Layout work's wider measure (TextAudit.h): with SNAPSHOT_TEXT_AUDIT=<file> in the environment every frame a
// ShellFixture settles is measured into <file>, each distinct text once, with the test that drew it, and the texts
// that meet in a frame into <file>.pairs. And with
// SNAPSHOT_TEXT_AUDIT_THEME=<THEME's value> (0 DARK … 3 SP-16 CLASSIC) those frames are drawn in that theme, whatever
// the test set: against() then compares nothing and writes no frame, and checks of a test's own on a theme's look
// may fail, which such a run does not look at.
class SuiteTextAudit
{
public:
    static SuiteTextAudit* get()
    {
        static SuiteTextAudit audit;
        return audit.file_ != nullptr ? &audit : nullptr;
    }
    bool forcesSkin() const noexcept { return forced_; }
    gui::theme::Skin skin() const noexcept { return skin_; }
    void frame(std::string_view screen, const gui::DrawList& dl)
    {
        const auto test = Catch::getResultCapture().getCurrentTestName();
        textaudit::rows(file_, atlas_, screen, dl, test, &seen_);
        std::fflush(file_);
        if (pairs_ != nullptr)
        {
            textaudit::pairs(pairs_, atlas_, screen, dl, test, &seen_);
            std::fflush(pairs_);
        }
    }

private:
    SuiteTextAudit()
    {
        const char* path = std::getenv("SNAPSHOT_TEXT_AUDIT");
        std::string error;
        if (path == nullptr || ! atlas_.loadFrom(std::string(APP_SOURCE_DIR) + "/resources/atlas", textaudit::kScale, error))
            return;
        if (const char* theme = std::getenv("SNAPSHOT_TEXT_AUDIT_THEME"))
        {
            forced_ = true;
            skin_ = gui::theme::skinFromPreference(static_cast<float>(std::atoi(theme)));
        }
        file_ = std::fopen(path, "w");
        if (file_ == nullptr)
            return;
        textaudit::header(file_);
        pairs_ = std::fopen((std::string(path) + ".pairs").c_str(), "w"); // the texts that meet, beside it
        if (pairs_ != nullptr)
            textaudit::pairsHeader(pairs_);
    }
    ~SuiteTextAudit()
    {
        if (file_ != nullptr)
            std::fclose(file_);
        if (pairs_ != nullptr)
            std::fclose(pairs_);
    }
    std::FILE* file_ = nullptr;
    std::FILE* pairs_ = nullptr;
    gui::GlyphAtlas atlas_;
    std::unordered_set<std::string> seen_;
    bool forced_ = false;
    gui::theme::Skin skin_ = gui::theme::Skin::Dark;
};

// The scrolling names of a frame built at ×0.625 (the unit's panel): how many it draws, how many the GPU backend may
// keep on top of its stored screen (gui::marqueesOnTop, with the frame's own bounds: all of them or none), and whether
// an outline drawn after a name surrounds it (a selected tile's, a focused card's).
struct NamesOnTop
{
    std::size_t names = 0, onTop = 0;
    bool outlined = false;
};
inline NamesOnTop namesOnTop(const gui::DrawList& dl)
{
    static const auto atlas = []
    {
        auto a = std::make_unique<gui::GlyphAtlas>();
        std::string error;
        REQUIRE(a->loadFrom(std::string(APP_SOURCE_DIR) + "/resources/atlas", 0.625f, error));
        return a;
    }();
    gui::FrameDiff diff(atlas.get());
    gui::DamageTracker damage;
    diff.diff(dl, damage);
    const auto bounds = diff.commandBounds();
    const auto commands = dl.commands();
    NamesOnTop out;
    for (std::size_t i = 0; i < commands.size(); ++i)
    {
        if (! commands[i].marquee)
            continue;
        ++out.names;
        for (std::size_t j = i + 1; j < commands.size(); ++j)
            out.outlined |= commands[j].op == gui::DrawCmd::Op::Stroke && bounds[j].x <= bounds[i].x &&
                            bounds[j].y <= bounds[i].y && bounds[j].right() >= bounds[i].right() &&
                            bounds[j].bottom() >= bounds[i].bottom();
    }
    std::array<std::size_t, gui::kMaxMarqueesOnTop> indices{}; // the renderer's own room
    long pixels = 0;
    out.onTop = gui::marqueesOnTop(dl, bounds, 0.625f, indices, pixels);
    return out;
}

struct ShellFixture
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    TableSource values;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000;
    std::vector<std::string> log;
    std::function<bool(const gui::UiCommand&)> onCommand; // the app's side of the screens' commands (none: refused)
    std::map<std::string, const void*, std::less<>> views; // demo view structs by name (the screens' fixtures)
    std::map<std::string, int, std::less<>> reads;         // how often the screens asked for each view

    explicit ShellFixture(bool darkReference = true)
    {
        if (darkReference)
            values.set("ui.theme", 0, 0); // a saved DARK: the reference frames' palette
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = &snapshot::measure;
        cfg.log = [this](const std::string& l) { log.push_back(l); };
        cfg.commands = [this](const gui::UiCommand& c) { return onCommand && onCommand(c); };
        cfg.views = [this](std::string_view n) -> const void* {
            ++reads[std::string(n)];
            const auto it = views.find(n);
            return it == views.end() ? nullptr : it->second;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
        homeTracks(shell->state());
        settle();
    }
    // The shell first: a screen's teardown may still read the views, the values and the log.
    ~ShellFixture() { shell.reset(); }
    ShellFixture(const ShellFixture&) = delete;
    ShellFixture& operator= (const ShellFixture&) = delete;
    gui::DrawList& settle(int frames = 2)
    {
        auto* audit = SuiteTextAudit::get();
        if (audit != nullptr && audit->forcesSkin())
            shell->state().skin = audit->skin();
        for (int i = 0; i < frames; ++i)
        {
            now += 1000;
            dl.clear();
            shell->frame(dl, now);
        }
        if (audit != nullptr)
            audit->frame(shell->current().id, dl);
        return dl;
    }
    // Renders the settled frame and compares it with golden `name`; true = pixel-identical.
    Diff against(std::string_view name)
    {
        gui::DrawList golden;
        std::string error;
        if (! loadGolden(name, golden, error))
            return Diff {-1, 0, 0, -1, -1};
        const auto& mine = settle();
        if (const auto* audit = SuiteTextAudit::get(); audit != nullptr && audit->forcesSkin())
            return Diff {}; // drawn in the audit's theme: there is no reference for it, and none is written
        const auto d = compare(render(golden), render(mine), name);
        if (! d.same())
            writeDl(mine, std::string(APP_ARTIFACT_DIR) + "/" + std::string(name) + "-v2.dl");
        return d;
    }
};
} // namespace snapshot
