// What the PROJECT screens need of the project lifecycle (PRJ-001…061, UI-316…319; v1 ui/screens/project/
// ProjectSource.h): list / create / open / save / remove / rename / duplicate, and the name rule (PRJ-004). The
// product implementation lives outside gui (over the project store); the app hands it to the screens through the
// "project" view (ProjectView). Without one the screens get an unavailable source: an empty list, the untitled
// project, every action reporting that project storage is not available. Message thread only. Completions may run
// later or at once; callers handle both.
//
// The lifecycle needs text arguments (project names) and progress callbacks, which a UiCommand cannot carry, so it is
// an interface the domain implements rather than a set of command ids.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gui::screens
{
struct ProjectEntry
{
    std::string name;
    std::optional<std::uintmax_t> bytes;
    std::int64_t sequence = 0;   // file metadata used only to estimate order
    std::optional<int> scenes;    // populated scenes, unknown when no native count is available
    bool external = false;        // on a removable volume (USB badge, PRJ-060)
    std::string location;         // badge text for external entries ("USB" or the volume name)
    std::string path;             // where it is (the source's key: two locations may hold the same name)
    bool foreign = false;         // a reference project (.prj) in a read-only location: OPEN imports it as a copy
    bool v1 = false;              // saved by freesp16 v1 (V1 badge): OPEN imports its stock project again
    std::array<std::uint64_t, 3> volumeId {}; // USB volume identity at scan time
    std::string mount {}; // the removable volume it is on: native projects and scene packages
    std::string seen {};  // a native project on a removable volume: what was there at scan time (app::Document::seenAt)
    // The boot stick stays mounted. Its projects are local for file operations, but still live on USB.
    std::string bootStickLabel {};

    bool hasLocationBadge() const { return external || v1 || ! bootStickLabel.empty(); }
    std::string_view locationLabel() const
    {
        if (! external && ! v1)
            return bootStickLabel.empty() ? std::string_view("Internal") : std::string_view(bootStickLabel);
        return location.empty() ? std::string_view("USB") : std::string_view(location);
    }
};

enum class ProjectSort : std::uint8_t
{
    Sequence,
    Name,
    Size,
    Scenes,
    Location
};
void sortProjects(std::vector<ProjectEntry>& rows, ProjectSort sort, bool reverse = false);
enum class SaveTarget : std::uint8_t
{
    Save,    // the current file (an unsaved project takes `name`)
    SaveAs,  // `name` in the projects folder
    SaveTo,  // `name` on an external location (SAVE TO USB, PRJ-060)
    Internal // `name` on the internal storage, whatever SAVE TO says
};

enum class PackageTarget : std::uint8_t
{
    Projects,
    Usb,
    Internal,
    ReplaceProjects, // the player said so
    ReplaceUsb,
    ReplaceInternal
};

// SAVE AS PACKAGE for DriftOS: the project in one file with its samples and plug-ins (domain/DriftPackage.h).
struct PackageRequest
{
    SaveTarget place = SaveTarget::SaveAs; // SaveAs, SaveTo or Internal
    std::string name;
    bool replace = false; // the player said so
    bool anyway = false;  // and that it is saved without what is missing
};
struct PackageResult
{
    bool saved = false;
    std::string message {};              // what was written, or why nothing was
    std::vector<std::string> missing {}; // nothing was written yet, because these would not be in it: the player decides
};
// How the plug-ins of a DriftOS package that was just opened stand to the ones that are installed.
struct PackagePlugins
{
    std::vector<std::string> offered; // in the package and not installed: "Reverie 0.12.1"
    std::vector<std::string> unknown; // those of them that did not come with DriftOS
    std::vector<std::string> absent;  // neither installed nor in the package
    std::vector<std::string> other;   // installed in another version, which stays
};

class ProjectSource
{
public:
    virtual ~ProjectSource() = default;
    virtual std::vector<ProjectEntry> list(ProjectSort) = 0;
    virtual const std::string& currentName() const = 0; // a reference: the title band reads it every frame
    virtual std::string currentPath() const { return {}; }
    virtual bool dirty() const = 0;                     // unsaved changes
    virtual void collectEdits() {} // before the player is asked about them: the latest turns of a plug-in's knobs count too
    virtual bool hasFile() const = 0;                   // saved at least once (else SAVE asks for a name)
    virtual bool untitled() const { return ! hasFile(); } // a new project: currentName() is only what the screens show
    virtual bool exists(std::string_view name) = 0;
    // A different bundle is already at the destination of SAVE AS or SAVE TO USB.
    virtual bool wouldReplace(SaveTarget target, std::string_view name)
    {
        return target != SaveTarget::SaveTo && exists(name);
    }
    // SAVE TO USB's places (the USB sticks it can save to), by name; empty: none, `why` says why. The screen asks which
    // one when there are several (chooseUsbTarget, by index), and save(SaveTo) writes to the one chosen.
    virtual std::vector<std::string> usbTargets(std::string& why)
    {
        why = "No USB stick: insert one to save to it";
        return {};
    }
    virtual void chooseUsbTarget(int index) { (void)index; }
    // Why nothing can be saved where UTILITY's SAVE TO points, and INTERNAL would do: no USB stick is in. Empty: it can.
    virtual std::string saveProblem() { return {}; }
    // There is an internal storage to choose beside the USB stick (SaveTarget::Internal), and whether SAVE TO is on it.
    virtual bool offersInternal() const { return false; }
    virtual bool savesToInternal() const { return false; }
    // PRJ-004 (UTF-8 in): empty = valid, else the reason in UI wording.
    virtual std::string validateName(std::string_view utf8) const = 0;
    // Why the open project may not be replaced now (CREATE NEW, OPEN): a take still armed, recording or finishing.
    // Empty = it may. The screens ask before their question; createNew() and open() check again.
    virtual std::string blocked() const { return {}; }
    // The same for IMPORT SCENE into one scene (-1 = the current one): an unsaved take there, or one on its way there.
    virtual std::string importBlocked(int scene = -1) const
    {
        (void) scene;
        return {};
    }
    // The project has takes not saved yet. Replacing it leaves their files in Recordings/.
    virtual bool unsavedTakes() const { return false; }
    // An untitled project takes the place of the open one: its first save names it. Returns why not (empty: done).
    virtual std::string createNew() = 0;
    virtual void open(const ProjectEntry&, std::function<void(float)> progress,
                      std::function<void(bool ok, std::string message, std::vector<std::string> missing)> done) = 0;
    // Before each manual SAVE or SAVE AS. The scan finishes on the UI thread, before any file is written.
    using SampleCheck = std::function<void(std::string error, std::vector<std::string> missing)>;
    virtual void checkSaveSamples(SampleCheck done) { done({}, {}); }
    // `done`: why it failed, or, when it saved, what the user should know (empty: nothing; the screen shows "Saved").
    virtual void save(SaveTarget, const std::string& name, std::function<void(float)> progress,
                      std::function<void(bool ok, std::string message)> done) = 0;
    virtual bool remove(const ProjectEntry&, std::string& error) = 0;
    virtual void requestRemove(const ProjectEntry& entry, std::function<void(bool, std::string)> done)
    {
        std::string error;
        const bool removed = remove(entry, error);
        done(removed, std::move(error));
    }
    virtual bool rename(const ProjectEntry&, const std::string& name, std::string& error) = 0;
    virtual bool duplicate(const ProjectEntry&, std::string& error) = 0;
    virtual void requestDuplicate(const ProjectEntry& entry, std::function<void(bool, std::string)> done)
    {
        std::string error;
        const bool copied = duplicate(entry, error);
        done(copied, std::move(error));
    }
    // SAVE AS PACKAGE (PRJ-007, manual A p.74): the project with its samples as one stock .tpkg named `name`. `done`
    // gets the message to show (what was written, or why not).
    virtual bool wouldReplacePackage(PackageTarget, std::string_view) { return false; }
    virtual void savePackage(const std::string& name, std::function<void(bool ok, std::string message)> done,
                             PackageTarget target = PackageTarget::Projects)
    {
        (void) name;
        (void) target;
        done(false, "SAVE AS PACKAGE is not available yet");
    }
    virtual bool wouldReplaceDriftPackage(SaveTarget, std::string_view) { return false; }
    virtual void saveDriftPackage(const PackageRequest&, std::function<void(PackageResult)> done)
    {
        done({false, "SAVE AS PACKAGE is not available yet"});
    }
    // Ends saveDriftPackage() or installPlugins() early: no package, and no plug-in that is not installed yet. `done` still
    // runs, with an empty message if nothing was made.
    virtual void cancelPackage() {}
    // After open() has opened a package. installPlugins() installs those `offered`.
    virtual PackagePlugins packagePlugins() { return {}; }
    virtual void installPlugins(std::function<void(bool ok, std::string message)> done) { done(true, {}); }
    // Export or import a stock .scn. PROJECT defaults to the current scene. SCENE MANAGER passes its focused slot.
    virtual std::string sceneExportName(int scene = -1) const { return "SCENE " + std::to_string(scene < 0 ? 1 : scene + 1); }
    // One of that name stays unless `replace`: the screen asks first.
    virtual bool wouldReplaceScene(std::string_view) { return false; }
    virtual void exportScene(const std::string& name, std::function<void(bool ok, std::string message)> done, int scene = -1,
                             bool replace = false)
    {
        (void) name, (void) scene, (void) replace;
        done(false, "EXPORT SCENE is not available yet");
    }
    virtual std::vector<ProjectEntry> scenePacks() { return {}; }
    using Listed = std::function<void(std::vector<ProjectEntry>)>;
    // Complete on the message thread. The screen may have closed during the scan.
    virtual void requestList(ProjectSort sort, bool scenes, Listed done)
    {
        done(scenes ? scenePacks() : list(sort));
    }
    virtual void importScene(const ProjectEntry& entry, std::function<void(bool ok, std::string message)> done, int scene = -1)
    {
        (void) entry, (void) scene;
        done(false, "IMPORT SCENE is not available yet");
    }
    virtual void cancel() {} // a running open (PRJ-051)
    // Once per frame while the screens show a job's Progress: forwards a polled progress to its callback.
    virtual void poll() {}
    // Bumped whenever the project list may have changed (v1: the session revision): the tables re-read it.
    virtual std::uint32_t revision() const { return 0; }
};

// The "project" view: the app's project source (null source = unavailable).
struct ProjectView
{
    ProjectSource* source = nullptr;
};

} // namespace gui::screens

namespace gui
{
class ScreenHost;
}

namespace gui::screens
{
// The view's source, else the unavailable one (null host too).
ProjectSource& projectSource(const ::gui::ScreenHost* host);
void importSceneWithProgress(ScreenHost&, const ProjectEntry&, int scene = -1);
void exportSceneWithProgress(ScreenHost&, const std::string& name, int scene = -1);

// The name a SAVE AS proposes: the current name with its trailing number incremented ("Groove_Sketch_03" →
// "Groove_Sketch_04"), "<name>_2" without one. The first SAVE of a new project proposes "Project_NNN" (the next free
// number).
std::string nextName(std::string_view name);
std::string newProjectName(ProjectSource&);
} // namespace gui::screens
