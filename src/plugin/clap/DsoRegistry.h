// One load of every CLAP binary (plan §10.2): base/os::DynLib + clap_entry->init once per file, kept until the
// registry is destroyed (at exit). PR #16 loaded and initialised the binary per instance and unloaded it with the
// instance, which breaks statically linked plug-ins (their C++ runtime and globals were torn down under live
// instances of the same file).
//
// init and deinit are counted per library, not per registry or path: dlopen gives one library (one clap_entry) for
// every spelling of its path and every registry that opens it, and CLAP forbids a second init before its deinit (a
// library built before CLAP 1.2 may refuse it, or free on deinit what live instances use). The first Dso of a
// library inits it, the last one released (a registry's destructor) deinits it.
//
// The live host and the offline renderer share one registry; acquire() and every factory call made through
// withFactoryLock() are serialised by one process-wide mutex (shared by every registry), so a library's init and
// its create_plugin never race (CLAP lets a plug-in assume the entry is not re-entered).
//
// Thread: any non-real-time thread (the message thread, the render worker, the probe process).
#pragma once

#include "base/Result.h"
#include "base/os/DynLib.h"
#include "plugin/clap/NamedFiles.h"

#include <clap/entry.h>
#include <clap/factory/plugin-factory.h>

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace plugin::clap
{
// The path clap_entry->init is given for the binary at `binary`: the binary itself, or on macOS the bundle around it
// (".../Name.clap/Contents/MacOS/Name" → ".../Name.clap", as CLAP asks).
std::string clapInitPath(const std::string& binary);

class Dso
{
public:
    const std::string& path() const noexcept { return path_; }
    const clap_plugin_entry_t& entry() const noexcept { return *entry_; }
    const clap_plugin_factory_t* pluginFactory() const noexcept { return factory_; }
    const void* factory(const char* id) const noexcept; // entry->get_factory (call under the registry lock)

private:
    friend class DsoRegistry;
    bool lockPending_ = false; // opened with LockMode::Later, its segments not locked yet (under the registry lock)
    std::string path_;
    base::os::DynLib lib_;
    const clap_plugin_entry_t* entry_ = nullptr;
    const clap_plugin_factory_t* factory_ = nullptr;
};

class DsoRegistry
{
public:
    DsoRegistry();
    ~DsoRegistry(); // deinit + unload every binary (no instance may outlive the registry)
    DsoRegistry(const DsoRegistry&) = delete;
    DsoRegistry& operator= (const DsoRegistry&) = delete;

    // When a binary opened after the app locked its memory (base::os::currentMemoryLocked) gets its segments locked.
    // Now: before acquire() returns. Later: LibraryLoader locks them in pieces and calls lockDone(); a Now caller that
    // gets the binary before that locks what is left itself, so no instance created through acquire(…, Now) runs code
    // that may still be read from storage on the audio thread.
    enum class LockMode : std::uint8_t
    {
        Now,
        Later
    };
    // The loaded, initialised binary at `path` (loaded on first use). Fails when it does not load, exports no
    // compatible clap_entry, its init fails or it has no plug-in factory. A failure is remembered (not retried until
    // forget(path)).
    base::Result<Dso*> acquire(const std::string& path, LockMode lock = LockMode::Now);
    // The binary's segments are locked (LockMode::Later): later acquire()s need not lock them.
    void lockDone(Dso& dso);
    void forget(const std::string& path); // drops a remembered failure (a new file at the same path)
    std::size_t loaded() const;
    // Loaded and initialised (its segments locked or not). Unless `wait`, does not wait: false while another thread
    // holds the registry's lock (opening a binary), so the message thread can ask every frame.
    bool holds(const std::string& path, bool wait = false) const;

    // Runs fn() with the factory lock held (create_plugin, preset discovery).
    template <typename Fn>
    auto withFactoryLock(Fn&& fn) -> decltype(fn())
    {
        std::lock_guard lock(libraryMutex());
        return fn();
    }

    ProjectFiles& files() noexcept { return files_; } // what the instances' states name

private:
    static void lockSegments(Dso& dso); // under the registry lock
    static std::mutex& libraryMutex() noexcept; // every registry's
    std::map<std::string, std::unique_ptr<Dso>> dsos_;
    std::map<std::string, base::Error> failed_;
    ProjectFiles files_;
};
} // namespace plugin::clap
