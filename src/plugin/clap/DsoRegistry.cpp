#include "plugin/clap/DsoRegistry.h"

#include "base/Log.h"
#include "base/os/Memory.h"

#include <clap/version.h>

#include <cstring>
#include <filesystem>

namespace plugin::clap
{
namespace
{
// The Dso objects of every registry that hold each library, by its clap_entry (under libraryMutex()).
std::map<const clap_plugin_entry_t*, int>& entryUsers()
{
    static std::map<const clap_plugin_entry_t*, int> users;
    return users;
}

// One more holder of `entry`: the first one inits the library. False = init failed (nothing to release).
bool holdEntry(const clap_plugin_entry_t& entry, const std::string& initPath)
{
    auto& users = entryUsers();
    if (auto it = users.find(&entry); it != users.end())
    {
        ++it->second;
        return true;
    }
    if (! entry.init(initPath.c_str()))
        return false;
    users.emplace(&entry, 1);
    return true;
}

// One holder fewer: the last one deinits the library (before its handle closes).
void releaseEntry(const clap_plugin_entry_t& entry)
{
    auto& users = entryUsers();
    const auto it = users.find(&entry);
    if (it == users.end() || --it->second > 0)
        return;
    users.erase(it);
    entry.deinit();
}
} // namespace

std::string clapInitPath(const std::string& binary)
{
    const std::filesystem::path p(binary);
    const auto macos = p.parent_path(), contents = macos.parent_path(), bundle = contents.parent_path();
    if (macos.filename() == "MacOS" && contents.filename() == "Contents" && bundle.extension() == ".clap")
        return bundle.string();
    return binary;
}

std::mutex& DsoRegistry::libraryMutex() noexcept
{
    static std::mutex m;
    return m;
}

DsoRegistry::DsoRegistry()
{
    // The shared statics exist before any registry, so they outlive every one (static registries included).
    static_cast<void>(libraryMutex());
    static_cast<void>(entryUsers());
}

const void* Dso::factory(const char* id) const noexcept
{
    return entry_ != nullptr && entry_->get_factory != nullptr ? entry_->get_factory(id) : nullptr;
}

DsoRegistry::~DsoRegistry()
{
    std::lock_guard lock(libraryMutex());
    for (auto& [path, dso] : dsos_)
        if (dso->entry_ != nullptr)
            releaseEntry(*dso->entry_);
    dsos_.clear(); // DynLib closes (the library stays mapped while another registry holds it)
}

void DsoRegistry::lockSegments(Dso& dso)
{
    dso.lockPending_ = false;
    if (! base::os::currentMemoryLocked())
        return;
    // The app locked its memory at start (mlockall(MCL_CURRENT)), which a library opened since does not inherit.
    const auto locked = base::os::lockModuleMemory(dso.entry_);
    if (locked)
        APP_LOG_INFO("clap", "%s: locked %zu KiB", dso.path_.c_str(), locked.lockedBytes / 1024);
    else
        APP_LOG_WARN("clap", "%s: locked %zu KiB, %zu KiB refused (%s)", dso.path_.c_str(), locked.lockedBytes / 1024,
                     locked.refusedBytes / 1024, locked.found ? std::strerror(locked.error) : "library not found");
}

void DsoRegistry::lockDone(Dso& dso)
{
    std::lock_guard lock(libraryMutex());
    dso.lockPending_ = false;
}

bool DsoRegistry::holds(const std::string& path, bool wait) const
{
    std::unique_lock lock(libraryMutex(), std::defer_lock);
    if (wait)
        lock.lock();
    else if (! lock.try_lock())
        return false;
    return dsos_.contains(path);
}

base::Result<Dso*> DsoRegistry::acquire(const std::string& path, LockMode lockMode)
{
    std::lock_guard lock(libraryMutex());
    if (auto it = dsos_.find(path); it != dsos_.end())
    {
        // Opened by the loader, which has not finished locking it: what is left is locked now (mlock of a locked range
        // only checks it).
        if (lockMode == LockMode::Now && it->second->lockPending_)
            lockSegments(*it->second);
        return it->second.get();
    }
    if (auto it = failed_.find(path); it != failed_.end())
        return it->second;

    auto fail = [&](std::string message, std::string detail) -> base::Result<Dso*> {
        base::Error e {std::move(message), std::move(detail)};
        failed_[path] = e;
        return e;
    };
    auto lib = base::os::DynLib::open(path);
    if (! lib)
        return fail("The plug-in file does not load", lib.error().detail);
    auto dso = std::make_unique<Dso>();
    dso->path_ = path;
    dso->lib_ = std::move(lib.value());
    dso->entry_ = static_cast<const clap_plugin_entry_t*>(dso->lib_.symbol("clap_entry"));
    if (dso->entry_ == nullptr)
        return fail("Not a CLAP plug-in (no clap_entry)", path);
    if (! clap_version_is_compatible(dso->entry_->clap_version))
        return fail("The plug-in needs a newer CLAP version", path);
    if (dso->entry_->init == nullptr || dso->entry_->get_factory == nullptr || dso->entry_->deinit == nullptr)
        return fail("The plug-in's clap_entry is incomplete", path);
    if (! holdEntry(*dso->entry_, clapInitPath(path)))
        return fail("The plug-in failed to initialise", path);
    dso->factory_ = static_cast<const clap_plugin_factory_t*>(dso->entry_->get_factory(CLAP_PLUGIN_FACTORY_ID));
    if (dso->factory_ == nullptr || dso->factory_->get_plugin_count == nullptr ||
        dso->factory_->get_plugin_descriptor == nullptr || dso->factory_->create_plugin == nullptr)
    {
        releaseEntry(*dso->entry_);
        return fail("The plug-in has no plug-in factory", path);
    }
    if (lockMode == LockMode::Now)
        lockSegments(*dso);
    else
        dso->lockPending_ = base::os::currentMemoryLocked();
    Dso* out = dso.get();
    dsos_.emplace(path, std::move(dso));
    return out;
}

void DsoRegistry::forget(const std::string& path)
{
    std::lock_guard lock(libraryMutex());
    failed_.erase(path);
}

std::size_t DsoRegistry::loaded() const
{
    std::lock_guard lock(libraryMutex());
    return dsos_.size();
}
} // namespace plugin::clap
