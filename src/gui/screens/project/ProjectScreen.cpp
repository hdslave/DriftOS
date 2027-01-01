// PROJECT, OPEN PROJECT, DELETE PROJECT, the name dialogs and RENDER AUDIO (07-ui-design/screens/project.md;
// UI-316…319, UID-850…862). PROJECT is a full-width list under a title band (the open project's name and `· edited`
// while dirty, UID-862) in the order CREATE NEW, OPEN, SAVE, SAVE AS, DELETE, SAVE AS PACKAGE, RENDER AUDIO, then the
// scene rows EXPORT SCENE, IMPORT SCENE and COPY CURRENT SCENE TO. Slot A shows BACK under PROJECT (the shell does it
// for the path through `project`, UID-851).
//   - Rotary turn moves the focus, push runs the row; a tap focuses and a tap on the focused row runs it (UI-341).
//     Default focus: the last row used in this session.
//   - Name entry is the shell's Dialog (864 × 320 + SoftwareKeyboard over the strip, UID-854) with a live
//     validateProjectName (PRJ-004; primary + DONE disabled while invalid, UID-855): SAVE (first save) and SAVE AS
//     (CANCEL · SAVE TO USB · SAVE TO INTERNAL with UTILITY's SAVE TO as the primary, or CANCEL · SAVE · SAVE TO USB
//     where there is no such choice), SAVE AS PACKAGE (which player it is for comes first), RENAME.
//   - CREATE NEW opens an untitled project at once (it asks first when dirty, UID-856). The first SAVE names it.
//   - CREATE NEW, OPEN and IMPORT SCENE are refused before their question while a take is in the way (blocked()).
//   - SAVE of a saved project asks nothing: a blocking Progress and a Toast; the list stays (UID-857). SAVE AS onto an
//     existing name asks REPLACE (destructive).
//   - OPEN PROJECT / DELETE PROJECT: a table NAME · TIME · SIZE · SCENES · LOCATION (USB badge for external projects, the
//     open project in accent with `✓ open`; tap a column heading to sort or reverse, UID-853); push asks first (OPEN:
//     "Open …?" + unsaved warning; DELETE: destructive, the open project disabled); SHIFT + push opens the project
//     actions list OPEN · RENAME… · DUPLICATE · DELETE… (UID-861; SHOW IN FINDER is host-only, not listed here).
//   - RENDER AUDIO (UID-858…860) is ui/screens/render/ (wired to the offline render service).
// The lifecycle calls go through ProjectSource (ProjectSource.h), which the app hands over in the "project" view; the
// snapshot tests have none (the unavailable source: the untitled project, empty lists).
#include "gui/screens/project/ProjectSource.h"
#include "base/Limits.h"
#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/screens/scenemanager/SceneManagerView.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/FileListTouch.h"
#include "gui/widgets/ListRow.h"
#include "gui/widgets/Progress.h"
#include "gui/widgets/TrackTile.h"
#include "gui/screens/Screens.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

constexpr RectF kTitle{16, 152, 1248, 48};
constexpr float kActionRowH = 43, kRowH = 44;
constexpr std::string_view kRows[] = {"CREATE NEW",      "OPEN",         "SAVE",         "SAVE AS",     "DELETE",
                                      "SAVE AS PACKAGE", "RENDER AUDIO", "EXPORT SCENE", "IMPORT SCENE",
                                      "COPY CURRENT SCENE TO"};
constexpr int kRowCount = static_cast<int>(std::size(kRows));
constexpr std::size_t kMissingShown = 6; // MISSING SAMPLES lists six names, then "and N more" (≤ 6 body lines)
constexpr const char* kHint = "1\xE2\x80\x93"
                              "64 characters; not / \\ : * ? \" < > |";

struct Memory
{
    int lastRow = 0;
    bool stockPackage = false; // SAVE AS PACKAGE was last for the stock SP-16
    ProjectSort sort = ProjectSort::Sequence;
    bool reverse = false;
};
Memory& memory()
{
    static Memory m;
    return m;
}

void toast(ScreenHost& shell, std::string_view text)
{
    ToastRequest t;
    t.text.assign(text);
    shell.showToast(std::move(t));
}

void message(ScreenHost& shell, glyph::Kind icon, std::string title, std::vector<std::string> lines,
             std::vector<MessageButton> buttons, int defaultButton, std::function<void(int)> onResult)
{
    MessageRequest r;
    r.icon = icon;
    r.title = std::move(title);
    r.lines = std::move(lines);
    r.buttons = std::move(buttons);
    r.defaultButton = defaultButton;
    r.onResult = std::move(onResult);
    shell.showMessage(std::move(r));
}

void error(ScreenHost& shell, std::string text)
{
    message(shell, glyph::Kind::Error, "ERROR", {std::move(text)}, {{"OK", ButtonStyle::Primary}}, -1, {});
}

// PanelTitle (project.md "PanelTitle"): 48 tall, surface-2 with radius 8 on the top corners, a border hairline under
// it, the title in `title` at x + 24, an optional summary in body text-2 right-aligned at x + w − 24.
void panelTitle(DrawList& dl, const UiContext& ctx, std::string_view title, std::string_view right)
{
    const auto& p = ctx.palette;
    dl.fill(kTitle, p.surface2, tk::radiusM);
    dl.fill({kTitle.x, kTitle.y + kTitle.h - 8, kTitle.w, 8}, p.surface2);
    draw::hline(dl, kTitle.x, kTitle.x + kTitle.w, kTitle.y + kTitle.h, p.border);
    dl.text(kTitle.x + 24, CapMid{kTitle.y + kTitle.h / 2}, Align::Left,
            p.driftos ? TextStyleId::Value : TextStyleId::Title, p.text1, title);
    if (! right.empty())
        dl.text(kTitle.x + kTitle.w - 24, CapMid{kTitle.y + kTitle.h / 2}, Align::Right, TextStyleId::Body, p.text2,
                right);
}

// The name dialog of project.md "SAVE AS and name dialogs".
void nameDialog(ScreenHost& shell, std::string title, std::string prompt, std::string text,
                std::vector<MessageButton> buttons, std::function<void(int, std::string)> onResult, int primary = 1,
                std::string done = {})
{
    DialogRequest r;
    r.title = std::move(title);
    r.prompt = std::move(prompt);
    r.text = std::move(text);
    r.hint = kHint;
    r.buttons = std::move(buttons);
    r.primary = primary;
    r.cancel = 0;
    r.done = std::move(done);
    r.validate = [h = &shell](std::string_view t) -> std::string { return projectSource(h).validateName(t); };
    r.onResult = [onResult = std::move(onResult)](int button, std::string_view t) { onResult(button, std::string(t)); };
    shell.showDialog(std::move(r));
}

// "A, B, C and 2 more": a message has room for nine lines.
std::string named(const std::vector<std::string>& names, std::size_t most = 6)
{
    std::string text;
    for (std::size_t i = 0; i < std::min(names.size(), most); ++i)
        text += (i == 0 ? "" : ", ") + names[i];
    return names.size() <= most ? text : text + " and " + std::to_string(names.size() - most) + " more";
}

// Keep the progress popup up during the check and write. Only SAVE ANYWAY skips the check.
void runSave(ScreenHost& shell, SaveTarget target, const std::string& name, bool anyway = false)
{
    ProgressRequest pr;
    pr.title = "SAVING";
    pr.detail = name;
    auto* progress = shell.showProgress(std::move(pr));
    if (progress != nullptr)
        progress->setIndeterminate(); // the writer currently only reports start and finish
    auto live = std::make_shared<Progress*>(progress);
    const auto write = [&shell, target, name, live] {
        projectSource(&shell).save(
            target, name,
            [live](float f)
            {
                if (*live != nullptr)
                    (*live)->set(f);
            },
            [&shell, live](bool ok, std::string text)
            {
                if (*live != nullptr)
                    (*live)->done();
                *live = nullptr;
                if (! ok)
                    error(shell, std::move(text));
                else if (! text.empty()) // saved, with what changed (parameters a newer version wrote)
                    message(shell, glyph::Kind::Caution, "SAVE", {"Saved.", std::move(text)},
                            {{"OK", ButtonStyle::Primary}}, -1, {});
                else
                    toast(shell, "Saved " + projectSource(&shell).currentName());
            });
    };
    if (anyway)
        return write();
    projectSource(&shell).checkSaveSamples(
        [&shell, target, name, live, write](std::string why, std::vector<std::string> missing) {
            if (why.empty() && missing.empty())
                return write();
            if (*live != nullptr)
                (*live)->done();
            *live = nullptr;
            if (! why.empty())
                return error(shell, std::move(why));
            message(shell, glyph::Kind::Caution, "MISSING SAMPLES",
                    {"Not found: " + named(missing) + ".", "Save the project without this audio?"},
                    {{"CANCEL", ButtonStyle::Plain}, {"SAVE ANYWAY", ButtonStyle::Primary}}, 0,
                    [&shell, target, name](int choice) {
                        if (choice == 1)
                            runSave(shell, target, name, true);
                    });
        });
}

// A save to `target` as `name`: asks REPLACE first when that place has a project of that name.
void saveChecked(ScreenHost& shell, SaveTarget target, const std::string& name)
{
    if (projectSource(&shell).wouldReplace(target, name))
    {
        message(shell, glyph::Kind::Caution, target == SaveTarget::Save ? "SAVE" : "SAVE AS",
                {"Replace the existing project " + name + "?"},
                {{"CANCEL", ButtonStyle::Plain}, {"REPLACE", ButtonStyle::Destructive}}, 0,
                [&shell, target, name](int b)
                {
                    if (b == 1)
                        runSave(shell, target, name);
                });
        return;
    }
    runSave(shell, target, name);
}

void savePackage(ScreenHost& shell, const std::string& name, PackageTarget target)
{
    auto& source = projectSource(&shell);
    if (const auto why = source.validateName(name); ! why.empty())
        return error(shell, why);
    auto* progress = shell.showProgress({"SAVING PACKAGE", name, false, {}});
    if (progress != nullptr)
        progress->setIndeterminate();
    source.savePackage(name, [&shell, progress](bool ok, std::string text) {
        if (progress != nullptr)
            progress->done();
        if (ok)
            toast(shell, text);
        else
            error(shell, std::move(text));
    }, target);
}

// Asks REPLACE first when there is a package of that name.
void savePackageChecked(ScreenHost& shell, const std::string& name, SaveTarget place)
{
    if (const auto why = projectSource(&shell).validateName(name); ! why.empty())
        return error(shell, why);
    const auto target = place == SaveTarget::SaveTo ? PackageTarget::Usb
                        : place == SaveTarget::Internal ? PackageTarget::Internal : PackageTarget::Projects;
    const auto replace = place == SaveTarget::SaveTo ? PackageTarget::ReplaceUsb
                         : place == SaveTarget::Internal ? PackageTarget::ReplaceInternal : PackageTarget::ReplaceProjects;
    if (! projectSource(&shell).wouldReplacePackage(target, name))
        return savePackage(shell, name, target);
    message(shell, glyph::Kind::Caution, "SAVE AS PACKAGE", {"Replace the existing package " + name + "?"},
            {{"CANCEL", ButtonStyle::Plain}, {"REPLACE", ButtonStyle::Destructive}}, 0,
            [&shell, name, replace](int b) {
                if (b == 1)
                    savePackage(shell, name, replace);
            });
}

// Goes on with `target`. Where UTILITY's SAVE TO points to a stick that is not in, it says so and offers INTERNAL.
void withPlace(ScreenHost& shell, std::string_view title, SaveTarget target, std::function<void(SaveTarget)> go)
{
    auto why = projectSource(&shell).saveProblem();
    if (why.empty())
        return go(target);
    message(shell, glyph::Kind::Caution, std::string(title), {std::move(why), "Save this project on INTERNAL?"},
            {{"CANCEL", ButtonStyle::Plain}, {"SAVE TO INTERNAL", ButtonStyle::Primary}}, -1,
            [go = std::move(go)](int b)
            {
                if (b == 1)
                    go(SaveTarget::Internal);
            });
}

// SAVE TO USB: no stick says why, one stick goes on there, several ask which one first.
void toUsb(ScreenHost& shell, const std::string& name, std::function<void()> go)
{
    auto& src = projectSource(&shell);
    if (auto why = src.validateName(name); ! why.empty())
        return error(shell, why);
    std::string why;
    auto places = std::make_shared<std::vector<std::string>>(src.usbTargets(why));
    if (places->empty())
        return error(shell, why);
    const auto choose = [&shell, go = std::move(go)](int index) {
        projectSource(&shell).chooseUsbTarget(index);
        go();
    };
    if (places->size() == 1)
        return choose(0);
    ListRequest r;
    r.title = "SAVE TO";
    for (std::size_t i = 0; i < places->size(); ++i)
        r.items.push_back({.label = (*places)[i], .value = static_cast<int>(i)});
    r.current = 0;
    r.onChoose = [choose, places](int index, const ListItem&) { choose(index); }; // keep the labels alive
    shell.showList(std::move(r));
}

// Asks for a name and a place, then goes on with both. `target`: what the place that SAVE TO points to is called.
using SaveThere = std::function<void(SaveTarget, const std::string& name)>;
void askNameAndPlace(ScreenHost& shell, const char* title, const char* prompt, SaveTarget target, std::string proposal,
                     const SaveThere& go)
{
    auto& source = projectSource(&shell);
    const auto toPlace = [&shell, title, target, go](const std::string& name) { // where SAVE TO points
        withPlace(shell, title, target, [name, go](SaveTarget there) { go(there, name); });
    };
    const auto toStick = [&shell, go](const std::string& name) {
        toUsb(shell, name, [name, go] { go(SaveTarget::SaveTo, name); });
    };
    if (! source.offersInternal())
        return nameDialog(
            shell, title, prompt, std::move(proposal),
            {{"CANCEL", ButtonStyle::Plain}, {"SAVE", ButtonStyle::Primary}, {"SAVE TO USB", ButtonStyle::Plain}},
            [toPlace, toStick](int button, const std::string& name)
            {
                if (button == 1)
                    toPlace(name);
                else if (button == 2)
                    toStick(name);
            });
    constexpr int kUsb = 1, kInternal = 2;
    const bool internal = source.savesToInternal();
    nameDialog(
        shell, title, prompt, std::move(proposal),
        {{"CANCEL", ButtonStyle::Plain}, {"SAVE TO USB", ButtonStyle::Plain}, {"SAVE TO INTERNAL", ButtonStyle::Plain}},
        [&shell, toPlace, toStick, go, internal](int button, const std::string& name)
        {
            std::string why;
            if (button == kInternal)
                go(SaveTarget::Internal, name);
            else if (button == kUsb && ! internal && projectSource(&shell).usbTargets(why).size() < 2)
                toPlace(name);
            else if (button == kUsb)
                toStick(name);
        },
        internal ? kInternal : kUsb, "SAVE");
}

// SAVE AS and the first SAVE.
void saveNamed(ScreenHost& shell, const char* title, SaveTarget target, std::string proposal)
{
    askNameAndPlace(shell, title, "Save current PROJECT as:", target, std::move(proposal),
                    [&shell](SaveTarget there, const std::string& name) { saveChecked(shell, there, name); });
}

// A package's progress with its CANCEL, after which the popup is gone.
struct PackageProgress
{
    PackageProgress(ScreenHost& shell, std::string title, std::string detail)
    {
        popup = shell.showProgress({std::move(title), std::move(detail), true, [&shell, off = cancelled] {
                                        *off = true;
                                        projectSource(&shell).cancelPackage();
                                    }});
        if (popup != nullptr)
            popup->setIndeterminate();
    }
    bool done() const // false: the player cancelled
    {
        if (! *cancelled && popup != nullptr)
            popup->done();
        return ! *cancelled;
    }
    std::shared_ptr<bool> cancelled = std::make_shared<bool>(false);
    Progress* popup = nullptr;
};

void saveDriftPackage(ScreenHost& shell, PackageRequest request)
{
    const PackageProgress progress(shell, "SAVING PACKAGE", request.name);
    projectSource(&shell).saveDriftPackage(request, [&shell, progress, request](PackageResult result) {
        const bool wanted = progress.done();
        if (result.saved)
            return toast(shell, result.message);
        if (! wanted)
            return;
        if (result.missing.empty())
            return error(shell, std::move(result.message));
        message(shell, glyph::Kind::Caution, "SAVE AS PACKAGE",
                {"Missing from the package: " + named(result.missing) + "."},
                {{"CANCEL", ButtonStyle::Plain}, {"SAVE ANYWAY", ButtonStyle::Primary}}, 0,
                [&shell, request](int b) {
                    auto again = request;
                    again.anyway = true;
                    if (b == 1)
                        saveDriftPackage(shell, std::move(again));
                });
    });
}

void saveDriftPackageChecked(ScreenHost& shell, SaveTarget place, const std::string& name)
{
    auto& source = projectSource(&shell);
    if (const auto why = source.validateName(name); ! why.empty())
        return error(shell, why);
    if (! source.wouldReplaceDriftPackage(place, name))
        return saveDriftPackage(shell, {place, name});
    message(shell, glyph::Kind::Caution, "SAVE AS PACKAGE", {"Replace the existing package " + name + "?"},
            {{"CANCEL", ButtonStyle::Plain}, {"REPLACE", ButtonStyle::Destructive}}, 0,
            [&shell, place, name](int b) {
                if (b == 1)
                    saveDriftPackage(shell, {place, name, true});
            });
}

// SAVE AS PACKAGE: which player it is for, then its name and place.
void saveAsPackage(ScreenHost& shell)
{
    ListRequest r;
    r.title = "PACKAGE PLAYS ON";
    r.items = {{.label = "DRIFTOS", .value = 0, .note = "With its samples and plug-ins"},
               {.label = "STOCK SP-16", .value = 1, .note = "With its samples. Plug-ins are left out"}};
    r.current = memory().stockPackage ? 1 : 0;
    r.onChoose = [&shell](int, const ListItem& item) {
        const bool stock = memory().stockPackage = item.value == 1;
        constexpr auto* kTitleText = "SAVE AS PACKAGE";
        constexpr auto* kPrompt = "Save current PROJECT as a package:";
        askNameAndPlace(shell, kTitleText, kPrompt, SaveTarget::SaveAs, projectSource(&shell).currentName(),
                        [&shell, stock](SaveTarget place, const std::string& name) {
                            if (stock)
                                savePackageChecked(shell, name, place);
                            else
                                saveDriftPackageChecked(shell, place, name);
                        });
    };
    shell.showList(std::move(r));
}

// After a DriftOS package was opened: the plug-ins it brings, and those that are different here.
void askPlugins(ScreenHost& shell)
{
    const auto plugins = projectSource(&shell).packagePlugins();
    constexpr std::size_t kNamed = 3;
    std::vector<std::string> lines;
    if (! plugins.unknown.empty()) // first: what does not fit on the screen is cut off at the end
        lines.push_back((plugins.unknown.size() == plugins.offered.size()
                             ? std::string("Not from a DriftOS release.")
                             : "Not from a DriftOS release: " + named(plugins.unknown, kNamed) + ".") +
                        " Install only if you trust who made the package.");
    if (! plugins.offered.empty())
        lines.push_back("In the package, but not installed here: " + named(plugins.offered, kNamed) + ".");
    if (! plugins.absent.empty())
        lines.push_back("Not installed and not in the package: " + named(plugins.absent, kNamed) + ".");
    if (! plugins.other.empty())
        lines.push_back("Your version stays: " + named(plugins.other, kNamed) + ".");
    if (lines.empty())
        return;
    if (plugins.offered.empty())
        return message(shell, glyph::Kind::Info, "PLUG-INS", std::move(lines), {{"OK", ButtonStyle::Primary}}, -1, {});
    message(shell, plugins.unknown.empty() ? glyph::Kind::Info : glyph::Kind::Caution, "PLUG-INS", std::move(lines),
            {{"NOT NOW", ButtonStyle::Plain}, {"INSTALL", ButtonStyle::Primary}}, plugins.unknown.empty() ? 1 : 0,
            [&shell](int b) {
                if (b != 1)
                    return;
                const PackageProgress progress(shell, "INSTALLING PLUG-INS", {});
                projectSource(&shell).installPlugins([&shell, progress](bool ok, std::string text) {
                    if (! progress.done() && text.empty())
                        return;
                    if (ok)
                        toast(shell, text);
                    else
                        error(shell, std::move(text));
                });
            });
}

// What replacing the open project loses: its unsaved changes, never the files of the takes recorded into it.
void addUnsaved(std::vector<std::string>& lines, const ProjectSource& src)
{
    if (! src.dirty())
        return;
    lines.push_back("Unsaved changes to " + src.currentName() + " will be lost.");
    if (src.unsavedTakes())
        lines.emplace_back("Its recordings stay in the Recordings folder.");
}

void createNew(ScreenHost& shell)
{
    auto& src = projectSource(&shell);
    if (auto why = src.blocked(); ! why.empty()) // before a question that could not be carried out
        return error(shell, std::move(why));
    const auto create = [&shell]
    {
        if (auto why = projectSource(&shell).createNew(); ! why.empty())
            return error(shell, std::move(why));
        // A new project starts on track 1: the selection is the UI's and would otherwise stay on the old project's track.
        shell.selectTrack(1);
        shell.home(); // after CREATE NEW: HOME
    };
    src.collectEdits();
    if (! src.dirty())
        return create();
    std::vector<std::string> lines {"Create a new project?"};
    addUnsaved(lines, src);
    message(shell, glyph::Kind::Caution, "CREATE NEW", std::move(lines),
            {{"CANCEL", ButtonStyle::Plain}, {"CREATE", ButtonStyle::Primary}}, -1,
            [create](int b)
            {
                if (b == 1)
                    create();
            });
}

void save(ScreenHost& shell)
{
    auto& src = projectSource(&shell);
    if (src.hasFile())
        return runSave(shell, SaveTarget::Save, src.currentName());
    // A new project gets a name of its own, an import that could not be saved keeps the one it came with.
    saveNamed(shell, "SAVE", SaveTarget::Save, src.untitled() ? newProjectName(src) : src.currentName());
}

void notYet(ScreenHost& shell, std::string_view what)
{
    toast(shell, std::string(what) + " is not available yet");
}

void copyCurrentScene(ScreenHost& shell)
{
    const int from = std::clamp(shell.state().scene - 1, 0, base::kScenes - 1);
    const auto* view = shell.viewAs<SceneManagerView>("sceneManager");
    auto labels = std::make_shared<std::array<std::string, base::kScenes>>();
    ListRequest request;
    request.title = "COPY CURRENT SCENE TO";
    for (int scene = 0; scene < base::kScenes; ++scene)
    {
        if (scene == from)
            continue;
        const auto index = static_cast<std::size_t>(scene);
        auto& label = (*labels)[index];
        label = "SCENE " + std::to_string(scene + 1);
        if (view != nullptr && index < view->scenes.size() && ! view->scenes[index].name.empty())
            label += "  " + std::string(view->scenes[index].name);
        request.items.push_back({.label = label, .value = scene});
    }
    request.current = 0;
    request.onChoose = [&shell, from, labels](int, const ListItem& item) {
        const int to = item.value;
        message(shell, glyph::Kind::Caution, "COPY SCENE",
                {"Replace " + (*labels)[static_cast<std::size_t>(to)] + " with SCENE " + std::to_string(from + 1) + "?"},
                {{"CANCEL", ButtonStyle::Plain}, {"COPY", ButtonStyle::Primary}}, 0,
                [&shell, from, to](int button) {
                    if (button != 1)
                        return;
                    if (shell.command({"scene.copyTo", from, to}))
                        toast(shell, "Scene copied");
                    else
                        toast(shell, "The scene was not changed");
                });
    };
    shell.showList(std::move(request));
}

// --- PROJECT ------------------------------------------------------------------------------------------------------
class ProjectList final : public Widget
{
public:
    explicit ProjectList(const BodyArgs& a) noexcept : shell_(a.host) {}
    RectF bounds() const noexcept override { return {16, L::contentTop, 1248, L::contentH}; }
    int focus() const noexcept { return memory().lastRow; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        auto& src = projectSource(shell_);
        src.poll(); // a running save's progress → its Progress popup
        const bool dirty = src.dirty();
        if (shell_ != nullptr)
            shell_->state().dirty = dirty;
        const auto& name = src.currentName();
        summary_.format("%.*s%s", static_cast<int>(name.size()), name.data(), dirty ? " \xC2\xB7  edited" : "");
        panelTitle(dl, ctx, "PROJECT", summary_.view());
        for (int i = 0; i < kRowCount; ++i)
        {
            ListRowModel m;
            m.label = kRows[i];
            m.zebra = i;
            m.focused = i == memory().lastRow;
            m.opens = true;
            m.labelX = 40;
            ListRow::draw(dl, ctx, {16, 200 + kActionRowH * static_cast<float>(i), 1248, kActionRowH}, m);
        }
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (shell_ == nullptr)
            return false;
        auto& row = memory().lastRow;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            row = std::clamp(row + e.value * (shell_->state().shift ? kRowCount : 1), 0, kRowCount - 1);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            run(row);
            return true;
        }
        if (touch::isTouch(e) && e.value == touch::kDown)
        {
            const float y = touch::y(e);
            const int i = static_cast<int>(std::floor((y - 200) / kActionRowH));
            if (y < 200 || i < 0 || i >= kRowCount)
                return false;
            if (i == row)
                run(i); // a tap on the focused row runs it
            row = i;
            return true;
        }
        return false;
    }

    void run(int row)
    {
        auto& shell = *shell_;
        memory().lastRow = row;
        switch (row)
        {
        case 0:
            createNew(shell);
            break;
        case 1:
            shell.open("project.open");
            break;
        case 2:
            save(shell);
            break;
        case 3:
        {
            auto& src = projectSource(shell_);
            auto proposal = nextName(src.currentName());
            for (int i = 0; i < 999 && src.exists(proposal); ++i)
                proposal = nextName(proposal);
            saveNamed(shell, "SAVE AS", SaveTarget::SaveAs, std::move(proposal));
            break;
        }
        case 4:
            shell.open("project.delete");
            break;
        case 5:
            saveAsPackage(shell);
            break;
        case 6:
            if (! shell.open("project.renderAudio"))
                notYet(shell, "RENDER AUDIO");
            break;
        case 7:
            nameDialog(shell, "EXPORT SCENE", "Save current SCENE as:", projectSource(shell_).sceneExportName(),
                       {{"CANCEL", ButtonStyle::Plain}, {"EXPORT", ButtonStyle::Primary}},
                       [&shell](int b, std::string name)
                       {
                           if (b != 1)
                               return;
                           auto& source = projectSource(&shell);
                           if (auto why = source.validateName(name); ! why.empty())
                               return toast(shell, why);
                           exportSceneWithProgress(shell, name);
                       });
            break;
        case 8:
            shell.open("project.importScene");
            break;
        case 9:
            copyCurrentScene(shell);
            break;
        default: // every row has its case above
            break;
        }
    }

private:
    ScreenHost* shell_;
    mutable FixedText<96> summary_;
};

// --- OPEN PROJECT / DELETE PROJECT -----------------------------------------------------------------------------------
class ProjectTable final : public Widget
{
public:
    static constexpr int kVisible = 8;
    static constexpr RectF kActions {1080, 152, 184, 48};
    static constexpr RectF kCancelScan {528, 482, 224, 64};
    struct Heading
    {
        ProjectSort key;
        float left, width;
        std::string_view label, first, reversed;
    };
    static constexpr std::array kHeadings {
        Heading {ProjectSort::Name, 16, 536, "NAME", "NAME ⌃", "NAME ⌄"},
        Heading {ProjectSort::Sequence, 552, 148, "TIME", "TIME ⌄", "TIME ⌃"},
        Heading {ProjectSort::Size, 700, 240, "SIZE", "SIZE ⌃", "SIZE ⌄"},
        Heading {ProjectSort::Scenes, 940, 160, "SCENES", "SCENES ⌄", "SCENES ⌃"},
        Heading {ProjectSort::Location, 1100, 164, "LOCATION", "LOCATION ⌃", "LOCATION ⌄"},
    };
    static constexpr RectF kRefresh {896, 152, 176, 48};
    // `importing`: IMPORT SCENE's chooser of scene files (.scn) instead of the projects.
    ProjectTable(const BodyArgs& a, bool deleting, bool importing = false)
        : shell_(a.host), deleting_(deleting), importing_(importing)
    {
        refresh();
    }
    RectF bounds() const noexcept override { return {16, L::contentTop, 1248, L::contentH}; }

    bool dirty(double nowMs) const override { return listing_ && wave_.dirty(nowMs); }

    void refresh(std::string previous = {})
    {
        if (previous.empty())
            previous = selectedPath();
        touch_.cancel();
        auto& src = projectSource(shell_);
        seen_ = src.revision();
        scanCancelled_ = false;
        listing_ = std::make_shared<bool>(true);
        src.requestList(memory().sort, importing_,
                        [this, ticket = std::weak_ptr<bool>(listing_), previous = std::move(previous)](auto rows) {
            if (ticket.expired())
                return; // closed or superseded
            listing_.reset();
            rows_ = std::move(rows);
            if (deleting_)
                std::erase_if(rows_, [](const ProjectEntry& row) { return row.foreign; });
            current_ = projectSource(shell_).currentPath();
            if (importing_ || memory().reverse)
                sortProjects(rows_, memory().sort, memory().reverse);
            restoreFocus(previous);
            if (shell_)
                shell_->requestRedraw();
        });
    }
    int focus() const noexcept { return focus_; }
    const std::vector<ProjectEntry>& rows() const noexcept { return rows_; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        projectSource(shell_).poll(); // a running load's progress → its Progress popup
        const auto order = memory().sort;
        const bool reverse = memory().reverse;
        summary_.format("%d %s%s", static_cast<int>(rows_.size()), importing_ ? "scene file" : "project",
                        rows_.size() == 1 ? "" : "s");
        const auto title = importing_ ? "IMPORT SCENE" : deleting_ ? "DELETE PROJECT" : "OPEN PROJECT";
        if (listing_)
        {
            panelTitle(dl, ctx, title, {});
            wave_.draw(dl, p, ctx.nowMs, shell_ && shell_->state().reduceMotion, {416, 246, 448, 154});
            Button::draw(dl, ctx, kCancelScan, {.label = "CANCEL"});
            dl.text(640, 438, Align::Centre, TextStyleId::Body, p.text2,
                    importing_ ? "Looking for scene files…" : "Looking for projects…");
            return;
        }
        if (! shell_ || ! shell_->viewAs<ProjectView>("project"))
            panelTitle(dl, ctx, title, summary_.view());
        else
        {
            panelTitle(dl, ctx, title, {});
            dl.text(kRefresh.x - 24, CapMid{176}, Align::Right, TextStyleId::Body, p.text2, summary_.view());
            Button::draw(dl, ctx, kRefresh, {.label = "REFRESH"});
            if (! importing_ && ! deleting_)
                Button::draw(dl, ctx, kActions, {.label = "ACTIONS", .style = ButtonStyle::Primary,
                                                .disabled = ! selectionVisible()});
        }
        dl.fill({16, 200, 1248, 48}, p.surface3);
        const auto caption = p.driftos ? TextStyleId::BodyStrong : TextStyleId::Caption;
        for (const auto& h : kHeadings)
        {
            const bool active = ! rows_.empty() && order == h.key;
            const float inset = h.key == ProjectSort::Name ? 40 : 16;
            dl.text(h.left + inset, CapMid{224}, Align::Left, caption, active ? p.text1 : p.text2,
                    active ? (reverse ? h.reversed : h.first) : h.label);
            if (active)
                dl.fill({h.left, 244, h.width, 4}, p.accent);
        }
        if (rows_.empty())
        {
            dl.text(640, 400, Align::Centre, TextStyleId::Body, p.text3,
                    scanCancelled_ ? "Scan cancelled. Tap REFRESH to try again."
                    : importing_ ? "No scene files yet. EXPORT SCENE makes one."
                    : deleting_ ? "No projects yet. SAVE makes one."
                                : "No projects here, on the internal disk or a USB stick. SAVE makes one.");
            return;
        }
        for (int i = first_; i < static_cast<int>(rows_.size()) && i < first_ + kVisible; ++i)
        {
            const auto& r = rows_[static_cast<std::size_t>(i)];
            const float y = 248 + kRowH * static_cast<float>(i - first_);
            const bool focused = i == focus_;
            const bool open = isOpen(r);
            const bool disabled = deleting_ && open;
            dl.fill({16, y, 1248, kRowH}, (i - first_) % 2 == 0 ? p.surface2 : p.surface1);
            if (focused)
            {
                draw::selectedRow(dl, p, {16, y, 1248, kRowH});
                dl.fill({16, y, 3, kRowH}, p.accent);
            }
            const float cy = y + kRowH / 2;
            // DRIFTOS: the names one size up, a long one shortened in the middle to keep its "open" mark in view.
            const auto style = p.driftos ? (focused ? TextStyleId::Title : TextStyleId::ValueS)
                                         : (focused ? TextStyleId::BodyStrong : TextStyleId::Body);
            constexpr std::string_view openLabel = "\xE2\x9C\x93 open";
            char fit[512];
            std::string_view name = r.name;
            if (ctx.measure)
            {
                const float openWidth = open ? ctx.measure(TextStyleId::Body, openLabel) + 16 : 0;
                name = TrackTile::middleTruncate(name, 716 - 56 - 16 - openWidth, style, ctx.measure, fit, sizeof fit);
            }
            dl.text(56, CapMid{cy}, Align::Left, style, disabled ? p.text3 : (open ? p.accent : p.text1), name);
            if (open)
            {
                const float w = ctx.measure ? ctx.measure(style, name) : 9.0f * static_cast<float>(name.size());
                dl.text(56 + w + 16, CapMid{cy}, Align::Left, TextStyleId::Body, disabled ? p.text3 : p.accent,
                        openLabel);
            }
            if (r.bytes)
            {
                constexpr double kKiB = 1024.0;
                FixedText<24> size;
                if (*r.bytes >= kKiB * kKiB)
                    size.format("%.1f MiB", *r.bytes / (kKiB * kKiB));
                else if (*r.bytes >= kKiB)
                    size.format("%.1f KiB", *r.bytes / kKiB);
                else
                    size.format("%ju B", *r.bytes);
                dl.text(716, CapMid{cy}, Align::Left, TextStyleId::Body, disabled ? p.text3 : p.text2, size.view());
            }
            if (r.scenes)
                scenes_.format("%d", *r.scenes);
            dl.text(956, CapMid{cy}, Align::Left, TextStyleId::Body, disabled ? p.text3 : p.text2,
                    r.scenes ? scenes_.view() : "—");
            if (r.external || r.v1)
            {
                const std::string_view badge =
                    r.location.empty() ? std::string_view("USB") : std::string_view(r.location);
                const auto label = TrackTile::middleTruncate(badge, 120, TextStyleId::Caption, ctx.measure, fit, sizeof fit);
                const float w = std::max(48.0f, (ctx.measure ? ctx.measure(TextStyleId::Caption, label) : 24.0f) + 16);
                dl.fill({1116, y + 11, w, 22}, p.surface3, tk::radiusXs);
                dl.text(1116 + w / 2, CapMid{y + 22}, Align::Centre, TextStyleId::Caption, p.text1, label);
            }
            else
                dl.text(1116, CapMid{cy}, Align::Left, TextStyleId::Body, p.text3, "Internal");
        }
        // Scrollbar (UID-904): thumb over a 300 lpx track at x 1256.
        const float frac = std::min(1.0f, static_cast<float>(kVisible) / static_cast<float>(rows_.size()));
        const float start = rows_.size() > static_cast<std::size_t>(kVisible)
                                ? static_cast<float>(first_) / static_cast<float>(rows_.size())
                                : 0.0f;
        dl.fill({1256, 252 + 300 * start, 4, std::max(16.0f, 300 * frac)}, p.borderStrong, 2);
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (shell_ == nullptr)
            return false;
        if (removing_)
            return true;
        if (projectSource(shell_).revision() != seen_)
            refresh();
        if (listing_)
        {
            if ((touch::isTouch(e) && e.value == touch::kDown && contains(kCancelScan, touch::x(e), touch::y(e))) ||
                (e.control == hal::Control::SelectorPush && e.kind == Kind::Press))
            {
                listing_.reset();
                scanCancelled_ = true;
                shell_->requestRedraw();
                return true;
            }
            return touch::isTouch(e) || e.control == hal::Control::Selector || e.control == hal::Control::SelectorPush;
        }
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            const int step = shell_->state().shift ? kVisible : 1;
            if (deleting_)
            {
                // Skip the open project at each row or page landing.
                for (int left = std::abs(e.value); left > 0; --left)
                {
                    const int before = focus_;
                    move(e.value > 0 ? step : -step);
                    if (focus_ == before)
                        break;
                }
            }
            else
                move(e.value * step);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            if (! rows_.empty() && ! selectionVisible())
                move(0);
            else if (shell_->state().shift && ! importing_)
                actions(focus_);
            else
                run(focus_);
            return true;
        }
        if (! touch::isTouch(e))
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kDown)
        {
            touch_.cancel();
            if (contains(kRefresh, x, y))
            {
                refresh();
                return true;
            }
            if (! importing_ && ! deleting_ && selectionVisible() && contains(kActions, x, y))
            {
                actions(focus_);
                return true;
            }
            for (const auto& h : kHeadings)
            {
                if (rows_.empty() || ! contains({h.left, 200, h.width, 48}, x, y))
                    continue;
                const auto previous = selectedPath();
                auto& m = memory();
                m.reverse = m.sort == h.key && ! m.reverse;
                m.sort = h.key;
                sortProjects(rows_, m.sort, m.reverse);
                restoreFocus(previous);
                return true;
            }
        }
        return touch_.handle(e, {16, 248, 1248, kRowH * kVisible}, kRowH, kVisible,
                             static_cast<int>(rows_.size()), first_, [this](int i) {
            if (disabled(i))
                return;
            if (i == focus_)
                run(i);
            else
                focus_ = i;
        });
    }

private:
    bool selectionVisible() const
    {
        return ! rows_.empty() && focus_ >= first_ && focus_ < first_ + kVisible;
    }

    std::string selectedPath() const
    {
        return rows_.empty() ? std::string() : rows_[static_cast<std::size_t>(focus_)].path;
    }

    void restoreFocus(const std::string& path)
    {
        touch_.cancel();
        if (! path.empty())
            for (std::size_t i = 0; i < rows_.size(); ++i)
                if (rows_[i].path == path)
                {
                    focus_ = static_cast<int>(i);
                    break;
                }
        first_ = std::clamp(first_, 0, std::max(0, static_cast<int>(rows_.size()) - kVisible));
        if (rows_.empty())
            focus_ = 0;
        else
            move(0);
    }

    bool isOpen(const ProjectEntry& entry) const
    {
        return ! current_.empty() && entry.path == current_ && ! entry.foreign;
    }
    bool disabled(int i) const
    {
        return deleting_ && i >= 0 && i < static_cast<int>(rows_.size()) &&
               isOpen(rows_[static_cast<std::size_t>(i)]);
    }
    void skipDisabled(int dir)
    {
        const int n = static_cast<int>(rows_.size());
        while (disabled(focus_) && focus_ + dir >= 0 && focus_ + dir < n)
            focus_ += dir;
    }
    void move(int d)
    {
        const int n = static_cast<int>(rows_.size());
        if (n == 0)
            return;
        focus_ = std::clamp(focus_ + d, 0, n - 1);
        if (disabled(focus_))
        {
            skipDisabled(d > 0 ? 1 : -1);
            if (disabled(focus_))
                skipDisabled(d > 0 ? -1 : 1);
        }
        // Keep one row of context around the focus (UID-170).
        if (focus_ < first_ + 1)
            first_ = std::max(0, focus_ - 1);
        if (focus_ > first_ + kVisible - 2)
            first_ = std::min(std::max(0, n - kVisible), focus_ - kVisible + 2);
    }

    void run(int i)
    {
        if (rows_.empty()) // a push on an empty list says so (it did nothing before)
        {
            if (scanCancelled_)
                return refresh();
            toast(*shell_, importing_ ? "No scene file to import"
                           : deleting_ ? "No project to delete" : "No project to open");
            return;
        }
        if (i < 0 || i >= static_cast<int>(rows_.size()) || disabled(i))
            return;
        const auto entry = rows_[static_cast<std::size_t>(i)];
        if (importing_)
            askImport(entry);
        else if (deleting_)
            askDelete(entry);
        else
            askOpen(entry);
    }

    // IMPORT SCENE: the file replaces the current scene (one undo step).
    void askImport(const ProjectEntry& entry)
    {
        auto& shell = *shell_;
        if (auto why = projectSource(shell_).importBlocked(); ! why.empty())
            return toast(shell, why);
        message(shell, glyph::Kind::Caution, "IMPORT SCENE",
                {"Import " + entry.name + " into the current SCENE?", "It replaces the scene (UNDO brings it back)."},
                {{"CANCEL", ButtonStyle::Plain}, {"IMPORT", ButtonStyle::Primary}}, -1,
                [&shell, entry](int b)
                {
                    if (b == 1)
                        importSceneWithProgress(shell, entry);
                });
    }

    void askOpen(const ProjectEntry& entry)
    {
        auto& shell = *shell_;
        auto& src = projectSource(shell_);
        if (auto why = src.blocked(); ! why.empty())
            return error(shell, std::move(why));
        std::vector<std::string> lines;
        if (entry.v1)
            lines = {entry.name + " was saved by freesp16 v1.", "Import its stock project again as a new project?",
                     "Changes made in v1 are not carried over."};
        else
            lines = {entry.foreign ? "Import " + entry.name + " from " + entry.location + " as a new project?"
                                   : "Open " + entry.name + "?"};
        src.collectEdits();
        addUnsaved(lines, src);
        message(shell, src.dirty() ? glyph::Kind::Caution : glyph::Kind::Info, "OPEN", std::move(lines),
                {{"CANCEL", ButtonStyle::Plain}, {"OPEN", ButtonStyle::Primary}}, -1,
                [&shell, entry](int b)
                {
                    if (b != 1)
                        return;
                    ProgressRequest pr;
                    pr.title = "LOADING";
                    pr.detail = entry.name;
                    auto cancelled = std::make_shared<bool>(false);
                    pr.cancellable = true;
                    pr.onCancel = [&shell, cancelled] {
                        *cancelled = true;
                        projectSource(&shell).cancel();
                    };
                    auto* loading = shell.showProgress(std::move(pr));
                    if (loading != nullptr)
                        loading->setIndeterminate();
                    projectSource(&shell).open(
                        entry, [loading, cancelled](float fraction) {
                            if (! *cancelled && loading && fraction > 0 && fraction < 1)
                            {
                                // The document is installed. Only the read phase can still be cancelled.
                                loading->disableCancel();
                                loading->set(fraction, "Preparing audio...");
                            }
                        },
                        [&shell, loading, cancelled, imported = entry.foreign || entry.v1](
                            bool ok, std::string why, std::vector<std::string> missing)
                        {
                            if (*cancelled)
                                return;
                            if (loading != nullptr)
                                loading->done();
                            if (! ok)
                            {
                                error(shell, std::move(why));
                                return;
                            }
                            shell.home(); // the saved screen is restored by the project session's Resume (PRJ-023)
                            if (why.empty() && missing.empty())
                                return askPlugins(shell);
                            {
                                std::vector<std::string> names;
                                const bool damaged = ! why.empty();
                                if (damaged)
                                {
                                    names.push_back(std::move(why));
                                    if (! missing.empty())
                                        names.emplace_back("Missing samples");
                                }
                                // Leave room for the recovery message to wrap.
                                const auto limit = damaged ? kMissingShown - 3 : kMissingShown;
                                for (std::size_t k = 0; k < missing.size() && k < limit; ++k)
                                    names.push_back(missing[k]);
                                if (missing.size() > limit)
                                    names.push_back("and " + std::to_string(missing.size() - limit) + " more");
                                const auto* title = "MISSING SAMPLES";
                                if (damaged && ! projectSource(&shell).hasFile())
                                    title = "PROJECT NOT SAVED";
                                else if (damaged)
                                    title = imported ? "PROJECT IMPORTED" : "PROJECT RECOVERY";
                                message(shell, glyph::Kind::Caution, title, std::move(names),
                                        {{"OK", ButtonStyle::Primary}}, -1, [&shell](int) { askPlugins(shell); });
                            }
                        });
                });
    }

    void askDelete(const ProjectEntry& entry)
    {
        auto& shell = *shell_;
        message(shell, glyph::Kind::Caution, "DELETE", {"Move " + entry.name + " to the Trash?"},
                {{"CANCEL", ButtonStyle::Plain}, {"DELETE", ButtonStyle::Destructive}}, 0,
                [this, entry](int b)
                {
                    if (b != 1 || removing_)
                        return;
                    removing_ = std::make_shared<bool>(true);
                    auto* progress = shell_->showProgress({"MOVING TO TRASH", entry.name, false, {}});
                    if (progress)
                    {
                        progress->setIndeterminate();
                        progress->showImmediately();
                    }
                    projectSource(shell_).requestRemove(entry,
                        [this, ticket = std::weak_ptr<bool>(removing_), progress, name = entry.name](bool ok, std::string why) {
                            if (ticket.expired())
                                return;
                            removing_.reset();
                            if (progress)
                                progress->done();
                            if (ok)
                                toast(*shell_, name + " moved to the Trash");
                            else
                                error(*shell_, std::move(why));
                            refresh();
                        });
                });
    }

    void actions(int i)
    {
        if (i < 0 || i >= static_cast<int>(rows_.size()))
            return;
        const auto entry = rows_[static_cast<std::size_t>(i)];
        ListRequest r;
        r.title = "PROJECT";
        const bool writable = ! entry.foreign; // a reference project (INTERNAL / USB .prj) is read-only
        r.items = {{"OPEN", {}, {}, 0},
                   {"RENAME\xE2\x80\xA6", {}, {}, 1, writable},
                   {"DUPLICATE", {}, {}, 2, writable},
                   {"DELETE\xE2\x80\xA6", {}, {}, 3, writable && ! isOpen(entry)}};
        r.onChoose = [this, entry](int, const ListItem& item)
        {
            auto& shell = *shell_;
            switch (item.value)
            {
            case 0:
                askOpen(entry);
                break;
            case 1:
                nameDialog(shell, "RENAME", "New name of " + entry.name + ":", entry.name,
                           {{"CANCEL", ButtonStyle::Plain}, {"RENAME", ButtonStyle::Primary}},
                           [this, entry](int b, std::string name)
                           {
                               std::string e;
                               if (b != 1 || name == entry.name)
                                   return;
                               if (! projectSource(shell_).rename(entry, name, e))
                                   return error(*shell_, e);
                               auto path = entry.path;
                               const auto start = path.find_last_of("/\\") + 1;
                               path.replace(start, entry.name.size(), name);
                               refresh(std::move(path));
                               toast(*shell_, "Renamed to " + name);
                           });
                break;
            case 2:
            {
                auto* progress = shell.showProgress({"DUPLICATING PROJECT", entry.name, false, {}});
                if (progress)
                    progress->setIndeterminate();
                projectSource(&shell).requestDuplicate(entry, [&shell, progress](bool ok, std::string text) {
                    if (progress)
                        progress->done();
                    if (! ok)
                        error(shell, text);
                    else if (! text.empty())
                        toast(shell, text);
                });
                break;
            }
            default:
                askDelete(entry);
                break;
            }
        };
        shell_->showList(std::move(r));
    }

    ScreenHost* shell_;
    bool deleting_;
    bool importing_;
    FileListTouch touch_;
    std::vector<ProjectEntry> rows_;
    std::string current_;
    int focus_ = 0, first_ = 0;
    std::uint32_t seen_ = 0;
    LoadingWave wave_ {280, 96};
    bool scanCancelled_ = false;
    std::shared_ptr<bool> listing_, removing_;
    mutable FixedText<64> summary_;
    mutable FixedText<8> scenes_;
};

std::unique_ptr<Widget> makeProjectList(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<ProjectList>(a);
}
std::unique_ptr<Widget> makeProjectTable(const ScreenSpec& s, const BodyArgs& a)
{
    return std::make_unique<ProjectTable>(a, s.id == "project.delete", s.id == "project.importScene");
}
} // namespace

void registerProject(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("ProjectList", &makeProjectList);
    bodies.add("ProjectTable", &makeProjectTable);
    screens.add(ScreenSpec {.id = "project",
                            .title = "PROJECT",
                            .parent = "home",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::Menu,
                            .rail = {},
                            .bodyComponent = "ProjectList",
                            .strip = {"PROJECT", {}, 0}});
    screens.add(ScreenSpec {.id = "project.open",
                            .title = "OPEN PROJECT",
                            .parent = "project",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::Menu,
                            .rail = {},
                            .bodyComponent = "ProjectTable",
                            .strip = {"OPEN PROJECT", {}, 0}});
    screens.add(ScreenSpec {.id = "project.delete",
                            .title = "DELETE PROJECT",
                            .parent = "project",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::Menu,
                            .rail = {},
                            .bodyComponent = "ProjectTable",
                            .strip = {"DELETE PROJECT", {}, 0}});
    screens.add(ScreenSpec {.id = "project.importScene",
                            .title = "IMPORT SCENE",
                            .parent = "project",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::Menu,
                            .rail = {},
                            .bodyComponent = "ProjectTable",
                            .strip = {"IMPORT SCENE", {}, 0}});
    // RENDER AUDIO (project.renderAudio): gui/screens/render/RenderScreen.cpp.
}
} // namespace gui::screens
