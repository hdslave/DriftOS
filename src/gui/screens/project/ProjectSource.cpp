#include "gui/screens/project/ProjectSource.h"

#include "base/FileOrder.h"
#include "gui/core/ScreenHost.h"
#include "gui/widgets/Progress.h"

#include <cctype>
#include <cstdio>

namespace gui::screens
{
namespace
{
constexpr const char* kWhy = "Project storage is not available";

// No source installed: nothing to list, every action explains why.
class UnavailableProjectSource final : public ProjectSource
{
public:
    std::vector<ProjectEntry> list(ProjectSort) override { return {}; }
    const std::string& currentName() const override { return name_; }
    bool dirty() const override { return false; }
    bool hasFile() const override { return false; }
    bool exists(std::string_view) override { return false; }
    std::string validateName(std::string_view utf8) const override
    {
        return utf8.empty() ? std::string("Enter a name") : std::string();
    }
    void create(const std::string&, std::function<void(bool, std::string)> done) override { done(false, kWhy); }
    void open(const ProjectEntry&, std::function<void(float)>,
              std::function<void(bool, std::string, std::vector<std::string>)> done) override
    {
        done(false, kWhy, {});
    }
    void save(SaveTarget, const std::string&, std::function<void(float)>,
              std::function<void(bool, std::string)> done) override
    {
        done(false, kWhy);
    }
    bool remove(const ProjectEntry&, std::string& error) override { return fail(error); }
    bool rename(const ProjectEntry&, const std::string&, std::string& error) override { return fail(error); }
    bool duplicate(const ProjectEntry&, std::string& error) override { return fail(error); }

private:
    static bool fail(std::string& error)
    {
        error = kWhy;
        return false;
    }
    std::string name_ = "Untitled";
};
} // namespace

ProjectSource& projectSource(const ScreenHost* host)
{
    static UnavailableProjectSource unavailable; // rt-ok: message thread
    const auto* v = host != nullptr ? host->viewAs<ProjectView>("project") : nullptr;
    return v != nullptr && v->source != nullptr ? *v->source : unavailable;
}

namespace
{
auto sceneProgress(ScreenHost& host, std::string title, const std::string& name)
{
    auto* progress = host.showProgress({std::move(title), name, false, {}});
    if (progress)
        progress->setIndeterminate();
    return [&host, progress](bool, std::string text) {
        if (progress)
            progress->done();
        if (! text.empty())
            host.showToast(text);
    };
}
} // namespace

void importSceneWithProgress(ScreenHost& host, const ProjectEntry& entry, int scene)
{
    projectSource(&host).importScene(entry, sceneProgress(host, "IMPORTING SCENE", entry.name), scene);
}

void exportSceneWithProgress(ScreenHost& host, const std::string& name, int scene)
{
    const auto write = [&host, name, scene](bool replace) {
        projectSource(&host).exportScene(name, sceneProgress(host, "EXPORTING SCENE", name), scene, replace);
    };
    if (! projectSource(&host).wouldReplaceScene(name))
        return write(false);
    MessageRequest ask;
    ask.icon = glyph::Kind::Caution;
    ask.title = "EXPORT SCENE";
    ask.lines = {"Replace the existing scene " + name + "?"};
    ask.buttons = {{"CANCEL", ButtonStyle::Plain}, {"REPLACE", ButtonStyle::Destructive}};
    ask.defaultButton = 0;
    ask.onResult = [write](int button) {
        if (button == 1)
            write(true);
    };
    host.showMessage(std::move(ask));
}

void sortProjects(std::vector<ProjectEntry>& rows, ProjectSort sort, bool reverse)
{
    const auto location = [](const ProjectEntry& entry) -> std::string_view {
        if (! entry.external && ! entry.v1)
            return "Internal";
        return entry.location.empty() ? std::string_view("USB") : std::string_view(entry.location);
    };
    std::sort(rows.begin(), rows.end(), [&](const auto& a, const auto& b) {
        if (sort == ProjectSort::Sequence && a.sequence != b.sequence)
            return reverse ? a.sequence < b.sequence : a.sequence > b.sequence;
        if (sort == ProjectSort::Size && a.bytes != b.bytes)
        {
            if (! a.bytes || ! b.bytes)
                return a.bytes.has_value();
            return reverse ? a.bytes > b.bytes : a.bytes < b.bytes;
        }
        if (sort == ProjectSort::Scenes && a.scenes != b.scenes)
        {
            if (! a.scenes || ! b.scenes)
                return a.scenes.has_value();
            return reverse ? a.scenes < b.scenes : a.scenes > b.scenes;
        }
        if (sort == ProjectSort::Location)
            if (const int order = base::compareNatural(location(a), location(b)))
                return reverse ? order > 0 : order < 0;
        if (const int order = base::compareNatural(a.name, b.name))
            return sort == ProjectSort::Name && reverse ? order > 0 : order < 0;
        return a.path < b.path;
    });
}

std::string nextName(std::string_view name)
{
    std::size_t digits = 0;
    while (digits < name.size() && std::isdigit(static_cast<unsigned char>(name[name.size() - 1 - digits])) != 0)
        ++digits;
    if (digits == 0 || digits > 9)
        return std::string(name) + "_2";
    const auto stem = name.substr(0, name.size() - digits);
    const long value = std::stol(std::string(name.substr(name.size() - digits))) + 1; // ≤ 10^9: 10 digits
    std::string number = std::to_string(value);
    if (number.size() < digits)
        number.insert(0, digits - number.size(), '0'); // keep the zero padding ("_009" → "_010")
    return std::string(stem) + number;
}

std::string newProjectName(ProjectSource& source)
{
    for (int i = 1; i < 1000; ++i)
    {
        char buf[24];
        std::snprintf(buf, sizeof buf, "Project_%03d", i);
        if (! source.exists(buf))
            return buf;
    }
    return "Project";
}
} // namespace gui::screens
