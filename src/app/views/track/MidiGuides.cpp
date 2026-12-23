#include "app/views/track/TrackShared.h"

#include "app/Document.h"
#include "app/SampleHost.h"
#include "base/os/File.h"
#include "domain/ModelSlots.h"
#include "domain/PluginState.h"
#include "domain/Projects.h"
#include "edit/CommandBus.h"
#include "edit/SetValue.h"
#include "gui/core/ScreenHost.h"
#include "gui/widgets/Progress.h"
#include "gui/widgets/ScaleMap.h"
#include "hal/Platform.h"
#include "midi/Guides.h"

#include <algorithm>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace app::track
{
namespace
{
namespace fs = std::filesystem;
constexpr std::size_t kMaxGuideBytes = 1u << 20;

struct GuideFile
{
    fs::path path;
    std::string maker, name;
    std::string source;
};
using Apply = std::function<void(const midi::GuideControl&)>;

// These reads have no partial result to show. Back/Cancel discards a late result without joining the worker.
template<class Work, class Finish>
void readInBackground(Shared& sh, std::string title, std::string detail, Work work, Finish finish)
{
    auto* host = sh.ctx.host;
    if (! sh.ctx.samples || ! sh.ctx.samples->workers().threads())
        return host->showToast("No MIDI guide worker available");
    auto cancelled = std::make_shared<bool>(false);
    auto* popup = host->showProgress({std::move(title), std::move(detail), true, [cancelled] { *cancelled = true; }});
    if (popup)
        popup->setIndeterminate();
    sh.ctx.samples->workers().run(std::move(work), [popup, cancelled, finish = std::move(finish)]() mutable {
        if (*cancelled)
            return;
        if (popup)
            popup->done();
        finish();
    });
}

void controls(gui::ScreenHost& host, base::Result<std::vector<midi::GuideControl>> parsed,
              bool extended, const Apply& apply)
{
    if (! parsed)
        return host.showToast(parsed.error().message);
    auto list = std::make_shared<std::vector<midi::GuideControl>>(std::move(parsed.value()));
    gui::ListRequest request;
    request.title = "INSTRUMENT CONTROLS";
    for (std::size_t i = 0; i < list->size(); ++i)
        if (extended || (*list)[i].type == midi::GuideControl::Type::Cc7)
            request.items.push_back({(*list)[i].name, (*list)[i].section, {}, static_cast<int>(i)});
    if (request.items.empty())
        return host.showToast("This guide has no 7-bit controls. Use CC3 or CC4.");
    request.grouped = true;
    request.onChoose = [list, apply](int, const gui::ListItem& item) {
        apply((*list)[static_cast<std::size_t>(item.value)]);
    };
    host.showList(std::move(request));
}

struct GuideRoot
{
    fs::path path;
    std::string source;
};

std::vector<GuideRoot> guideRoots(const AppContext& ctx)
{
    std::vector<GuideRoot> roots;
    if (ctx.document != nullptr)
        roots.push_back({ctx.document->dataDir() / "MIDI" / "Guides", "Library"});
    if (ctx.platform != nullptr)
        for (const auto& volume : ctx.platform->storage().volumes())
            if (volume.removable && ! volume.mountPoint.empty())
            {
                const fs::path mount(volume.mountPoint);
                const auto source = mount.filename().string();
                roots.push_back({mount / "MIDI" / "Guides", source});
                roots.push_back({mount / "PIONEER DJ SAMPLER" / "MIDI" / "Guides", source});
            }
    return roots;
}

void addFiles(std::vector<GuideFile>& out, const GuideRoot& root, bool drums, std::string maker = {})
{
    constexpr std::size_t kMaxGuideFiles = 2048;
    std::error_code ec;
    for (auto it = fs::directory_iterator(root.path, fs::directory_options::skip_permission_denied, ec);
         ! ec && it != fs::directory_iterator() && out.size() < kMaxGuideFiles; it.increment(ec))
    {
        std::error_code e;
        const auto status = it->symlink_status(e);
        const auto path = it->path();
        const auto leaf = path.filename().string();
        if (e || leaf.empty() || leaf.front() == '.')
            continue;
        if (fs::is_regular_file(status) && domain::projects::extensionIs(path, ".csv"))
        {
            const bool trigger = domain::projects::extensionIs(path.stem(), ".triggers");
            if (trigger == drums)
                out.push_back({path, maker, trigger ? path.stem().stem().string() : path.stem().string(), root.source});
        }
        else if (maker.empty() && fs::is_directory(status))
            addFiles(out, {path, root.source}, drums, leaf);
    }
}

std::vector<GuideFile> guideFiles(const std::vector<GuideRoot>& roots, bool drums)
{
    std::vector<GuideFile> files;
    for (const auto& root : roots)
        addFiles(files, root, drums);
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) {
        return std::tie(a.maker, a.name, a.path) < std::tie(b.maker, b.name, b.path);
    });
    return files;
}

const model::Track& target(const Shared& sh, int scene, int track)
{
    return sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
}

struct DrumMaps : std::enable_shared_from_this<DrumMaps>
{
    static constexpr int kFoundryPads = -1; // the list's entry of a Foundry track; 0 = General MIDI, then the files

    explicit DrumMaps(Shared& shared) : sh(shared) {}
    Shared& sh;
    gui::DrumMapView view;

    bool current(int scene, int track, std::uint64_t generation) const
    {
        if (sh.bus().generation() != generation || sh.scene() != scene || sh.track() != track)
            return false;
        const auto& t = target(sh, scene, track);
        return (t.type == model::TrackType::Midi || t.type == model::TrackType::As1 ||
                (t.type == model::TrackType::Plugin && ! t.isFrozen())) &&
               t.midiScale.type == model::scales::kDrumMap;
    }

    void apply(int scene, int track, std::string title, const std::vector<midi::DrumTrigger>* triggers)
    {
        auto scale = target(sh, scene, track).midiScale;
        scale.drumMapName = std::move(title);
        scale.drumNames = {};
        scale.drumNotes = model::scales::kDefaultDrumNotes;
        if (triggers != nullptr)
        {
            scale.drumNotes.fill(model::scales::kDrumOff);
            for (std::size_t i = 0; i < std::min(triggers->size(), scale.drumNotes.size()); ++i)
            {
                scale.drumNotes[i] = static_cast<std::uint8_t>((*triggers)[i].note);
                scale.drumNames[i] = (*triggers)[i].name;
            }
        }
        store(scene, track, std::move(scale));
    }

    void applyFoundry(int scene, int track)
    {
        auto scale = target(sh, scene, track).midiScale;
        model::drums::setFoundryPads(scale);
        store(scene, track, std::move(scale));
    }

    void store(int scene, int track, model::MidiScale scale)
    {
        if (scale != target(sh, scene, track).midiScale)
            sh.bus().execute(edit::makeSetValue("DRUM MAP", domain::midiScaleValue(scene, track),
                                               std::move(scale), edit::Coalesce::No));
    }

    bool open()
    {
        if (sh.ctx.samples == nullptr || sh.ctx.host == nullptr)
            return false;
        const int scene = sh.scene(), track = sh.track();
        const auto generation = sh.bus().generation();
        if (! current(scene, track, generation))
            return false;
        auto files = std::make_shared<std::vector<GuideFile>>();
        readInBackground(sh, "FINDING DRUM MAPS", {}, [files, roots = guideRoots(sh.ctx)] { *files = guideFiles(roots, true); },
            [weak = weak_from_this(), files, scene, track, generation] {
                const auto part = weak.lock();
                if (! part || ! part->current(scene, track, generation))
                    return;
                gui::ListRequest list;
                list.title = "SELECT DRUM MAP";
                if (domain::plugins::isFoundry(target(part->sh, scene, track)))
                    list.items.push_back({"FOUNDRY PADS", {}, {}, kFoundryPads});
                list.items.push_back({"GM (STANDARD)", {}, {}, 0});
                list.grouped = true;
                for (std::size_t i = 0; i < files->size(); ++i)
                {
                    const auto& file = (*files)[i];
                    list.items.push_back({file.name, file.maker, {}, static_cast<int>(i + 1), true, file.source});
                }
                list.onChoose = [weak, files, scene, track, generation](int, const gui::ListItem& item) {
                    if (const auto owner = weak.lock(); owner && owner->current(scene, track, generation))
                    {
                        if (item.value == kFoundryPads)
                            owner->applyFoundry(scene, track);
                        else if (item.value == 0)
                            owner->apply(scene, track, {}, nullptr);
                        else
                            owner->read((*files)[static_cast<std::size_t>(item.value - 1)], scene, track, generation);
                    }
                };
                part->sh.ctx.host->showList(std::move(list));
            });
        return true;
    }

    void read(GuideFile file, int scene, int track, std::uint64_t generation)
    {
        const auto path = file.path;
        const auto name = file.name;
        auto result = std::make_shared<base::Result<std::vector<midi::DrumTrigger>>>(
            base::Result<std::vector<midi::DrumTrigger>>::failure("Could not read the drum map"));
        readInBackground(sh, "READING DRUM MAP", name, [result, path] {
            if (auto bytes = base::os::readFile(path.string(), kMaxGuideBytes))
                *result = midi::readTriggers({reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size()});
        }, [weak = weak_from_this(), result, file = std::move(file), scene, track, generation] {
            const auto owner = weak.lock();
            if (! owner || ! owner->current(scene, track, generation))
                return;
            if (! *result)
            {
                owner->sh.toast(result->error().message);
                return;
            }
            owner->apply(scene, track, file.maker.empty() ? file.name : file.maker + " " + file.name, &result->value());
        });
    }
};
} // namespace

void registerMidiGuides(UiRouter& router, Shared& sh)
{
    auto drums = std::make_shared<DrumMaps>(sh);
    router.addView("midi.drumMap", [drums] {
        const auto& scale = target(drums->sh, drums->sh.scene(), drums->sh.track()).midiScale;
        drums->view = {scale.drumMapName, scale.drumNames};
        return static_cast<const void*>(&drums->view);
    });
    router.addCommand("midi.drumMap", [drums](const gui::UiCommand&) { return drums->open(); });
    router.addCommand("midi.guideFiles", [&sh](const gui::UiCommand& command) {
        auto* host = sh.ctx.host;
        if (host == nullptr || command.a < 1 || command.a > 4 ||
            command.b < 0 || command.b >= base::kKnobs || (command.a == 1 && command.b < 2))
            return false;

        auto guides = std::make_shared<std::vector<GuideFile>>();
        const auto scope = host->state().trackScope();
        const auto generation = sh.bus().generation();
        const auto type = target(sh, sh.scene(), sh.track()).type;
        const auto current = [&sh, host, scope, generation, type] {
            return sh.bus().generation() == generation && host->state().trackScope() == scope &&
                   target(sh, sh.scene(), sh.track()).type == type;
        };
        const int page = command.a, column = command.b;
        readInBackground(sh, "FINDING MIDI GUIDES", {},
                         [guides, roots = guideRoots(sh.ctx)] { *guides = guideFiles(roots, false); },
                         [&sh, host, guides, current, page, column] {
            if (! current())
                return;
            if (guides->empty())
                return host->showToast("Add a MIDI guide CSV to MIDI/Guides");
            gui::ListRequest request;
            request.title = "LIBRARY / USB GUIDES";
            request.grouped = true;
            for (std::size_t i = 0; i < guides->size(); ++i)
                request.items.push_back({(*guides)[i].name, (*guides)[i].maker, {}, static_cast<int>(i)});
            request.onChoose = [&sh, host, guides, current, page, column](int, const gui::ListItem& item) {
                if (! current())
                    return;
                using Result = base::Result<std::vector<midi::GuideControl>>;
                auto parsed = std::make_shared<Result>(Result::failure("Could not read the MIDI guide"));
                const auto& file = (*guides)[static_cast<std::size_t>(item.value)];
                readInBackground(sh, "READING MIDI GUIDE", file.name, [parsed, path = file.path] {
                    auto bytes = base::os::readFile(path.string(), kMaxGuideBytes);
                    if (! bytes)
                        *parsed = bytes.error();
                    else
                        *parsed = midi::readGuide({reinterpret_cast<const char*>(bytes->data()), bytes->size()});
                }, [&sh, host, parsed, current, page, column] {
                    if (! current())
                        return;
                    controls(*host, std::move(*parsed), page >= 3, [&sh, current, page, column](const auto& control) {
                        if (current())
                            assignMidiControl(sh, page, column, static_cast<model::MidiControlMode>(control.type),
                                              control.number, control.name);
                    });
                });
            };
            host->showList(std::move(request));
        });
        return true;
    });
}
} // namespace app::track
