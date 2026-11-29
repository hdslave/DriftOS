#include "app/views/system/SystemViews.h"

#include "app/Document.h"
#include "app/UiRouter.h"
#include "base/os/File.h"
#include "domain/MidiImport.h"
#include "domain/Projects.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "hal/Platform.h"
#include "services/interop/sp16/ProjectSidecar.h"
#include "services/library/AudioFile.h"
#include "services/library/FileOps.h"
#include "services/library/Workers.h"
#include "services/store/AtomicWriter.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace app
{
namespace
{
namespace fs = std::filesystem;
namespace sp = services::interop::sp16;
using services::library::FileOps;
constexpr std::size_t kMaxMidiFileBytes = 16u << 20; // bounded Standard MIDI file input

struct Entry
{
    std::string label;
    std::function<void()> action;
};

class Files : public std::enable_shared_from_this<Files>
{
public:
    explicit Files(AppContext& context) : ctx_(context) {}

    void frame()
    {
        if (worker_)
            worker_->pump();
    }

    bool open()
    {
        if (ctx_.host == nullptr || ctx_.document == nullptr)
            return false;
        const auto root = ctx_.document->projectsDir().parent_path();
        std::vector<Entry> entries {{"LIBRARY", [this, root] { folder(root, root, false); }}};
        if (ctx_.platform != nullptr)
            for (const auto& volume : ctx_.platform->storage().volumes())
                if (volume.removable && ! volume.mountPoint.empty())
                    entries.push_back({volume.label, [this, path = fs::path(volume.mountPoint), ro = volume.readOnly] {
                        folder(path, path, ro);
                    }});
        list("FILES", std::move(entries));
        return true;
    }

private:
    void list(std::string_view title, std::vector<Entry> entries)
    {
        auto items = std::make_shared<std::vector<Entry>>(std::move(entries));
        gui::ListRequest request;
        request.title = title;
        for (std::size_t i = 0; i < items->size(); ++i)
            request.items.push_back({(*items)[i].label, {}, {}, static_cast<int>(i)});
        if (request.items.empty())
            request.items.push_back({"EMPTY FOLDER", {}, {}, -1});
        request.onChoose = [items](int, const gui::ListItem& item) {
            if (item.value >= 0)
                (*items)[static_cast<std::size_t>(item.value)].action();
        };
        ctx_.host->showList(std::move(request));
    }

    void folder(const fs::path& path, const fs::path& root, bool readOnly)
    {
        std::vector<Entry> actions;
        if (path != root)
            actions.push_back({"PARENT FOLDER", [this, path, root, readOnly] { folder(path.parent_path(), root, readOnly); }});
        else
            actions.push_back({"LOCATIONS", [this] { open(); }});
        actions.push_back({"DISK SPACE", [this, path] {
            std::error_code ec;
            const auto space = fs::space(path, ec);
            if (ec)
                return ctx_.host->showToast("Could not read disk space");
            info("DISK SPACE", {sizeText(space.available) + " free", sizeText(space.capacity) + " total"});
        }});
        if (! readOnly)
        {
            actions.push_back({"NEW FOLDER", [this, path, root] { newFolder(path, root); }});
            if (! busy_ && ! clipboard_.empty())
                actions.push_back({"PASTE COPY", [this, path, root] { paste(path, root); }});
        }
        std::error_code ec;
        std::vector<fs::directory_entry> files;
        for (auto it = fs::directory_iterator(path, fs::directory_options::skip_permission_denied, ec);
             ! ec && it != fs::directory_iterator(); it.increment(ec))
        {
            const auto name = it->path().filename().string();
            std::error_code entryError;
            const auto status = it->symlink_status(entryError);
            if (! entryError && ! name.empty() && name.front() != '.' && ! fs::is_symlink(status) &&
                ! domain::projects::extensionIs(it->path(), sp::kProjectSidecarSuffix) &&
                (fs::is_directory(status) || fs::is_regular_file(status)))
                files.push_back(*it);
        }
        if (ec)
            ctx_.host->showToast("Could not read the folder");
        std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) {
            return a.path().filename() < b.path().filename();
        });
        for (const auto& entry : files)
        {
            auto child = entry.path();
            std::error_code typeError;
            if (entry.is_directory(typeError))
                actions.push_back({child.filename().string() + "/", [this, child, root, readOnly] {
                    folder(child, root, readOnly);
                }});
            else
                actions.push_back({child.filename().string(), [this, child, path, root, readOnly] {
                    chooseFile(child, path, root, readOnly);
                }});
        }
        list("FILES", std::move(actions));
    }

    void chooseFile(const fs::path& file, const fs::path& path, const fs::path& root, bool readOnly)
    {
        std::vector<Entry> actions;
        if (domain::projects::extensionIs(file, ".mid") || domain::projects::extensionIs(file, ".midi"))
            actions.push_back({"IMPORT TO TRACK", [this, file] { confirmImport(file); }});
        actions.push_back({"FILE INFO", [this, file] { fileInfo(file); }});
        actions.push_back({"COPY", [this, file, path, root, readOnly] {
            clipboard_ = file;
            folder(path, root, readOnly);
        }});
        actions.push_back({"BACK TO FILES", [this, path, root, readOnly] { folder(path, root, readOnly); }});
        list("FILE ACTIONS", std::move(actions));
    }

    static std::string sizeText(std::uintmax_t bytes)
    {
        constexpr double kMiB = 1024.0 * 1024.0;
        char text[40];
        std::snprintf(text, sizeof(text), "%.1f MB", static_cast<double>(bytes) / kMiB);
        return text;
    }

    void info(std::string_view title, std::vector<std::string> lines)
    {
        gui::MessageRequest request;
        request.title = title;
        request.lines = std::move(lines);
        request.buttons = {{"OK", gui::ButtonStyle::Primary}};
        request.defaultButton = 0;
        ctx_.host->showMessage(std::move(request));
    }

    void fileInfo(const fs::path& file)
    {
        if (busy_)
            return;
        if (! worker_)
            worker_ = std::make_unique<services::library::Workers>(1);
        busy_ = true;
        auto lines = std::make_shared<std::vector<std::string>>();
        worker_->run(
            [lines, file] {
                lines->push_back(file.filename().string());
                std::error_code e;
                const auto size = fs::file_size(file, e);
                if (! e)
                    lines->push_back(sizeText(size));
                if (! services::library::isAudioFileName(file.filename().string()))
                    return;
                if (const auto audio = services::library::probeAudioFile(file); audio)
                {
                    const auto& a = audio.value();
                    char text[72];
                    std::snprintf(text, sizeof(text), "%.2f s  |  %.0f Hz  |  %d ch", a.seconds(), a.sampleRate, a.channels);
                    lines->emplace_back(text);
                    if (a.loopStart && a.loopEnd)
                        lines->push_back("Loop " + std::to_string(*a.loopStart) + "–" + std::to_string(*a.loopEnd));
                }
            },
            [weak = weak_from_this(), lines] {
                if (const auto self = weak.lock())
                {
                    self->busy_ = false;
                    self->info("FILE INFO", std::move(*lines));
                }
            });
    }

    void confirmImport(const fs::path& file)
    {
        const auto* selection = ctx_.state();
        if (selection == nullptr || ctx_.bus == nullptr)
            return;
        const int s = selection->scene - 1, p = selection->pattern - 1, t = selection->selectedTrack - 1;
        gui::MessageRequest request;
        request.title = "IMPORT MIDI FILE";
        request.lines = {file.filename().string(), "Replace the steps on track " + std::to_string(t + 1) + "?",
                         "Starts in pattern " + std::to_string(p + 1) + "."};
        request.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"IMPORT", gui::ButtonStyle::Primary}};
        request.defaultButton = 0;
        request.onResult = [this, file, s, p, t](int result) {
            if (result != 1)
                return;
            auto bytes = base::os::readFile(file.string(), kMaxMidiFileBytes);
            if (! bytes)
                return ctx_.host->showToast(bytes.error().message);
            auto imported = domain::importMidiFile(*ctx_.bus, bytes.value(), s, p, t);
            if (! imported)
                return ctx_.host->showToast(imported.error().message);
            const auto& stats = imported.value();
            auto text = std::to_string(stats.notes) + " notes imported";
            if (stats.dropped != 0)
                text += ", " + std::to_string(stats.dropped) + " skipped";
            ctx_.host->showToast(text);
        };
        ctx_.host->showMessage(std::move(request));
    }

    void newFolder(const fs::path& path, const fs::path& root)
    {
        gui::DialogRequest request;
        request.title = "NEW FOLDER";
        request.prompt = "Folder name";
        request.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"CREATE", gui::ButtonStyle::Primary}};
        request.validate = [](std::string_view name) {
            const auto error = domain::projects::validateName(name);
            return error ? std::string(*error) : std::string{};
        };
        request.onResult = [this, path, root](int button, std::string_view name) {
            if (button != 1)
                return;
            const FileOps files(ctx_.document->systemDir() / "trash");
            auto made = files.newFolder(path, name);
            if (! made)
                ctx_.host->showToast(made.error().message);
            folder(path, root, false);
        };
        ctx_.host->showDialog(std::move(request));
    }

    static base::Result<void> copy(const fs::path& source, const fs::path& path, const fs::path& trash)
    {
        const FileOps files(trash);
        auto copied = files.copy(source, path);
        if (! copied)
            return copied.error();
        if (! domain::projects::extensionIs(source, ".prj"))
            return {};
        std::error_code ec;
        const auto sidecar = source.string() + std::string(sp::kProjectSidecarSuffix);
        if (! fs::is_regular_file(sidecar, ec))
            return {};
        const auto target = copied.value().string() + std::string(sp::kProjectSidecarSuffix);
        auto extra = base::os::readFile(sidecar, sp::kMaxProjectSidecarBytes);
        if (extra && ! fs::exists(target, ec) && ! ec &&
            services::store::AtomicWriter::writeFileAtomically(target, extra.value()))
            return {};
        fs::remove(copied.value(), ec);
        return base::Result<void>::failure("Could not copy the project sidecar");
    }

    void paste(const fs::path& path, const fs::path& root)
    {
        if (busy_)
            return;
        if (! worker_)
            worker_ = std::make_unique<services::library::Workers>(1);
        busy_ = true;
        auto result = std::make_shared<base::Result<void>>();
        worker_->run(
            [result, source = clipboard_, path, trash = ctx_.document->systemDir() / "trash"] {
                *result = copy(source, path, trash);
            },
            [weak = weak_from_this(), result] {
                if (const auto self = weak.lock())
                {
                    self->busy_ = false;
                    self->ctx_.host->showToast(*result ? "File copied" : result->error().message);
                }
            });
        folder(path, root, false);
    }

    AppContext& ctx_;
    fs::path clipboard_;
    bool busy_ = false;
    std::unique_ptr<services::library::Workers> worker_;
};
} // namespace

void registerFilesApp(UiRouter& router, AppContext& context)
{
    auto files = std::make_shared<Files>(context);
    router.addFrame([files](double) { files->frame(); });
    router.addCommand("system.files", [files](const gui::UiCommand&) { return files->open(); });
}
} // namespace app
