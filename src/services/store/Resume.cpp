#include "services/store/Resume.h"

#include "base/os/File.h"
#include "services/store/AtomicWriter.h"
#include "services/store/Autosave.h"
#include "services/store/Bundle.h"
#include "services/store/Cbor.h"

#include <algorithm>
#include <system_error>

namespace services::store
{
namespace fs = std::filesystem;
using base::Result;

namespace
{
constexpr const char* kResumeFormat = "freesp16-resume";

bool hasProject(const fs::path& bundle)
{
    std::error_code ec;
    return ! bundle.empty() && fs::is_regular_file(bundle / "manifest.cbor", ec);
}

void replaceMove(const fs::path& from, const fs::path& to)
{
    std::error_code ec;
    if (! fs::exists(from, ec))
        return;
    fs::remove_all(to, ec);
    fs::rename(from, to, ec);
    if (ec)
        fs::remove_all(from, ec); // never leave it where the next start would find it again
}

int bounded(const cbor::Value* v, int lo, int hi)
{
    return v != nullptr && v->isInt() ? static_cast<int>(std::clamp<std::int64_t>(v->asInt(), lo, hi)) : lo;
}
} // namespace

Resume::Resume(Config config) : config_(std::move(config)) {}

std::optional<Resume::Record> Resume::read() const
{
    auto bytes = base::os::readFile(resumeFile().string(), 64 * 1024);
    if (! bytes)
        return std::nullopt;
    auto v = cbor::decode(bytes.value(), {.depth = 8});
    if (! v || ! v.value().isMap())
        return std::nullopt;
    const auto& m = v.value();
    const auto* format = m.find(1);
    const auto* project = m.find(2);
    if (format == nullptr || ! format->isText() || format->asText() != kResumeFormat || project == nullptr ||
        ! project->isText())
        return std::nullopt;
    Record r;
    r.project = fs::path(project->asText());
    if (r.project.empty())
    {
        const auto* untitled = m.find(5);
        if (untitled == nullptr || ! untitled->isBool())
            return std::nullopt;
        r.untitledAutosave = untitled->asBool();
    }
    else if (! r.project.is_absolute())
        return std::nullopt;
    if (const auto* s = m.find(3); s != nullptr && s->isMap())
    {
        r.selection.scene = bounded(s->find(1), 0, 15);
        r.selection.pattern = bounded(s->find(2), 0, 15);
        r.selection.track = bounded(s->find(3), 0, 15);
        if (const auto* screen = s->find(4); screen != nullptr && screen->isText())
            r.selection.screen = screen->asText().substr(0, 64);
    }
    r.earlyExits = bounded(m.find(4), 0, 1000);
    if (const auto* manifest = m.find(6); manifest != nullptr && manifest->isText())
        r.manifestId = manifest->asText();
    return r;
}

Result<void> Resume::write(const Record& r) const
{
    cbor::Value sel(cbor::Map {});
    sel.set(1, r.selection.scene);
    sel.set(2, r.selection.pattern);
    sel.set(3, r.selection.track);
    sel.set(4, r.selection.screen);
    cbor::Value root(cbor::Map {});
    root.set(1, kResumeFormat);
    root.set(2, r.project.string());
    root.set(3, std::move(sel));
    root.set(4, r.earlyExits);
    if (r.project.empty())
        root.set(5, r.untitledAutosave);
    if (! r.manifestId.empty())
        root.set(6, r.manifestId);
    std::error_code ec;
    fs::create_directories(config_.systemDir, ec);
    if (ec)
        return Result<void>::failure("Could not save the resume state: cannot create " + config_.systemDir.string(),
                                     ec.message());
    const auto bytes = cbor::encode(root);
    return AtomicWriter::writeFileAtomically(resumeFile(), std::span<const std::byte>(bytes.data(), bytes.size()));
}

fs::path Resume::quarantine()
{
    const auto rec = read();
    const auto untitled = Autosave::fileFor(config_.autosaveDir, "Untitled", true);
    const bool only = rec && rec->project.empty() && rec->untitledAutosave && hasProject(untitled);
    std::error_code ec;
    fs::create_directories(crashedDir(), ec);
    replaceMove(resumeFile(), crashedDir() / "resume.cbor");
    const auto kept = crashedDir() / "resume.sixteen";
    if (! only)
    {
        replaceMove(copyBundle(), kept);
        return {};
    }
    // A project without a file is nowhere but in its autosave copy, which the new project's would replace. It is not
    // deleted when it cannot be moved (a full disk): the caller may find it a place.
    fs::remove_all(kept, ec);
    fs::rename(untitled, kept, ec);
    return ec ? untitled : kept;
}

fs::path Resume::projectNow(const Record& r, const std::vector<fs::path>& folders) const
{
    // A manifest id is of a project on another stick: that one waits for its stick.
    if (r.project.empty() || ! r.manifestId.empty() || hasProject(r.project) || ! hasProject(copyBundle()))
        return r.project;
    const auto saved = bundleManifestId(copyBundle());
    for (const auto& folder : folders)
        if (const auto there = folder / r.project.filename(); hasProject(there) && bundleManifestId(there) == saved)
            return there;
    return r.project;
}

StartupDecision Resume::atStartup(bool resumeEnabled, const std::vector<fs::path>& folders)
{
    std::lock_guard lock(mutex_);
    StartupDecision d;
    std::error_code ec;
    auto rec = read();
    if (rec)
        d.identity = projectNow(*rec, folders);
    if (fs::exists(guardDir(), ec))
    {
        d.setAside = quarantine();
        fs::remove_all(guardDir(), ec);
        fs::remove(watchMarker(), ec);
        d.crashed = true;
        d.message = "The last project was not reopened because DriftOS stopped while loading it.";
        return d;
    }
    if (fs::exists(watchMarker(), ec))
    {
        fs::remove(watchMarker(), ec);
        if (rec)
        {
            ++rec->earlyExits;
            if (rec->earlyExits >= kMaxEarlyExits)
            {
                d.setAside = quarantine();
                d.crashed = true;
                d.message = "The last project was not reopened because DriftOS stopped twice soon after opening it.";
                return d;
            }
            (void) write(*rec);
        }
    }
    if (! resumeEnabled || ! rec)
        return d;
    d.selection = rec->selection;
    if (rec->project.empty())
    {
        if (rec->untitledAutosave)
            if (auto copy = Autosave::newerThan(config_.autosaveDir, "Untitled", {}))
            {
                d.source = *copy;
                d.kind = StartupDecision::Kind::Resume;
            }
        return d;
    }
    const bool present = hasProject(d.identity);
    const bool changed = present && ! rec->manifestId.empty() && bundleManifestId(d.identity) != rec->manifestId;
    if (present && ! changed)
        d.source = d.identity;
    else if (hasProject(copyBundle()) &&
             (rec->manifestId.empty() || bundleManifestId(copyBundle()) == rec->manifestId))
    {
        d.source = copyBundle();
        d.message = "The last project is unavailable. Its resume copy restored patterns and sample references, "
                    "but contains no sample audio or plug-in states. Reconnect the original files before saving. "
                    "Project location: " + rec->project.string();
    }
    else
    {
        d.message = "The last project is unavailable at " + rec->project.string() + ".";
        return d;
    }
    d.kind = StartupDecision::Kind::Resume;
    // From the resume copy too: its unsaved changes are nowhere else, and the first quiet moment would delete them.
    d.newerAutosave = Autosave::newerThan(config_.autosaveDir, rec->project.stem().string(), d.identity, rec->project,
                                          d.source);
    return d;
}

Result<void> Resume::beginLoad()
{
    std::lock_guard lock(mutex_);
    std::error_code ec;
    fs::create_directories(guardDir(), ec);
    if (ec)
        return Result<void>::failure("Could not create " + guardDir().string(), ec.message());
    (void) base::os::syncDirectory(config_.systemDir.string());
    return {};
}

void Resume::endLoad(bool ok)
{
    std::lock_guard lock(mutex_);
    if (ok)
        (void) AtomicWriter::writeFileAtomically(watchMarker(), std::string_view("resumed\n"));
    std::error_code ec;
    fs::remove_all(guardDir(), ec);
}

void Resume::settle()
{
    std::lock_guard lock(mutex_);
    std::error_code ec;
    if (! fs::exists(watchMarker(), ec))
        return;
    fs::remove(watchMarker(), ec);
    if (auto rec = read(); rec && rec->earlyExits != 0)
    {
        rec->earlyExits = 0;
        (void) write(*rec);
    }
}

Result<void> Resume::markLoaded(const fs::path& bundle, const Selection& selection, const fs::path& source,
                                std::string_view manifestId)
{
    std::lock_guard lock(mutex_);
    std::error_code ec;
    fs::create_directories(config_.systemDir, ec);
    if (ec)
        return Result<void>::failure("Could not save the resume state: cannot create " + config_.systemDir.string(),
                                     ec.message());
    const auto old = read();
    Result<void> copied;
    const auto& saved = source.empty() ? bundle : source;
    if (hasProject(saved))
    {
        // The project's own files only: samples and plugin states stay where the project has them.
        AtomicWriter copy(copyBundle());
        copied = copy.carryOver(saved,
                                [](const fs::path& rel)
                                {
                                    const auto name = rel.generic_string();
                                    return name.find('/') != std::string::npos || rel.extension() != ".cbor";
                                });
        if (copied)
            copied = copy.commit();
    }
    else if (! old || old->project != bundle)
        fs::remove_all(copyBundle(), ec); // another project's copy: never resume it under this name
    Record r;
    r.project = bundle;
    r.selection = selection;
    r.manifestId = manifestId;
    if (old && old->project == bundle)
        r.earlyExits = old->earlyExits;
    if (auto w = write(r); ! w)
        return w;
    return copied;
}

Result<void> Resume::updateSelection(const Selection& selection)
{
    std::lock_guard lock(mutex_);
    auto rec = read();
    if (! rec)
        return {};
    rec->selection = selection;
    return write(*rec);
}

Result<void> Resume::recordUntitled()
{
    std::lock_guard lock(mutex_);
    if (const auto old = read(); old && old->project.empty() && old->untitledAutosave)
        return {};
    return write({.project = {}, .untitledAutosave = true});
}

Result<void> Resume::saveForStandby(const fs::path& bundle, const Selection& selection, bool dirty)
{
    std::lock_guard lock(mutex_);
    Record rec {.project = bundle, .selection = selection, .untitledAutosave = bundle.empty() && dirty};
    if (const auto old = read(); old && old->project == bundle)
        rec.manifestId = old->manifestId;
    if (auto result = write(rec); ! result)
        return result;
    std::error_code ec;
    fs::remove(watchMarker(), ec);
    if (ec)
        return Result<void>::failure("Could not clear the resume watch", ec.message());
    return {};
}

fs::path Resume::setAside()
{
    std::lock_guard lock(mutex_);
    auto kept = quarantine();
    std::error_code ec;
    fs::remove(watchMarker(), ec);
    return kept;
}

void Resume::forget()
{
    std::lock_guard lock(mutex_);
    std::error_code ec;
    fs::remove(resumeFile(), ec);
    fs::remove_all(copyBundle(), ec);
    fs::remove(watchMarker(), ec);
}
} // namespace services::store
