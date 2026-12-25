// Autosave (plan §11.1; v1 PRJ-030/031 ported to bundles): a copy of the edited project in
// <system>/autosave/<name>.sixteen — never the user's bundle — written on a worker from a snapshot, rewriting only the
// chunks changed since the last copy (the rest is hard-linked by the bundle writer). Neither the snapshot (a piece per
// tick(), ProjectCopy.h) nor the writing (Pace.h) is done in one go, so a copy made while music plays leaves the audio
// thread its share of the cache and the memory bus.
// A project without a saved bundle uses <system>/autosave/untitled/<name>.sixteen.
//
// When: tick() (once per UI-loop iteration, after the bus's flush) writes when the project has unsaved changes not in
// the copy yet and the first of them is 60 s old while the transport is stopped, 5 min old while it plays.
// writeBlocking() writes at once on the caller (the POWER key, a termination signal, a lost device). A user save makes
// the copy stale: onSaved() removes it.
//
// An import that has no saved bundle yet (setImport) has its name and its source files in the copy too. When they do
// not fit on the disk, the copy is written without them, and again whole after the next interval.
//
// The copy's autosave.cbor names the project and the bundle state the edits started from (the CRC of the bundle's
// manifest), so newerThan() needs no clock — the unit's clock restarts at 2016 on every boot.
// Cost on the message thread: the scenes changed since the last snapshot, 48 KB of them a tick.
#pragma once

#include "base/Limits.h"
#include "base/Result.h"
#include "base/threads/ThreadMap.h"
#include "edit/CommandBus.h"
#include "services/store/Pace.h"
#include "services/store/ProjectCopy.h"

#include <bitset>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace services::store
{
class Autosave
{
public:
    static constexpr double kIdleIntervalMs = 60000.0;
    static constexpr double kPlayingIntervalMs = 300000.0;
    static constexpr const char* kHeaderFile = "autosave.cbor";

    struct Config
    {
        std::filesystem::path folder; // <data>/System/autosave
        double idleIntervalMs = kIdleIntervalMs, playingIntervalMs = kPlayingIntervalMs;
        const base::threads::ThreadMap* threads = nullptr; // the Worker role's scheduling (null: inherited)
        // Runs on the writing thread once a copy of a project without a file is on the disk. Nothing else leads back
        // to that copy at the next start, so a failure here fails the write, which is then made again.
        std::function<base::Result<void>()> recordUntitled {};
        Pace::Rate pace {};                                // of a write in the background
    };

    // A new snapshot gives defaulted chunks valid checksums again. Keep the restriction on
    // saving over the original through later restarts, until the user saves a new copy.
    struct Protection
    {
        std::bitset<1 + base::kScenes> damagedChunks {};
        bool readOnly = false;
    };

    struct Header
    {
        std::string name;
        std::filesystem::path project; // the bundle the copy belongs to ("" for a project never saved)
        std::uint32_t base = 0;        // stampOf(project) when the edits started
        Protection protection {};
        std::string title {};          // an import never saved: the name it was opened with (a file name)
    };

    Autosave(edit::CommandBus& bus, Config config);
    ~Autosave(); // waits for a write in flight
    Autosave(const Autosave&) = delete;
    Autosave& operator= (const Autosave&) = delete;

    // Off: no timed copies. writeBlocking() still writes, and a copy that no longer holds anything unsaved still goes.
    void setEnabled(bool on) noexcept { enabled_ = on; }
    bool enabled() const noexcept { return enabled_; }
    void setIdleInterval(double ms) noexcept { config_.idleIntervalMs = ms; }
    double idleInterval() const noexcept { return config_.idleIntervalMs; }
    // The project being edited (after new / open / save as / rename). The next copy is complete.
    void setTarget(std::string name, std::filesystem::path bundle);
    void setProtection(Protection protection) noexcept { protection_ = protection; }
    // The project is an import never saved, called `title`, its source files in `folder`. Until the next setTarget.
    void setImport(std::string title, std::filesystem::path folder);

    void tick(double nowMs, bool playing); // message thread
    bool writeNow();                       // starts a write; false when nothing is unsaved or one runs
    base::Result<void> writeBlocking();    // waits for a write in flight, then writes on the caller if needed
    void waitForWrite();                    // finish the current write, keeping pending edits
    void hurry(bool on) noexcept;           // the write in flight without its rests, for whoever waits to see it done
    // The project setTarget() was told of has these unsaved changes, in no copy yet.
    void setUnsaved(const edit::DirtyChunks& changes) { pending_ = changes; }
    // Another save of the project comes first: no copy starts while this is called every frame instead of tick(). A
    // write in flight keeps its pace. True once none is.
    bool standAside();
    ProjectCopy& snapshot() noexcept { return snapshot_; } // for that save too
    // The saved state that the edits start from is the one in `saved` now: a maintenance edit changed the bundle, or the
    // project came from a copy because its stick is out. One that cannot be read changes nothing.
    void refreshBase(const std::filesystem::path& saved);
    // The user saved the bundle: the copy is stale. `since`: chunks edited after the save's snapshot (a background
    // save), still unsaved, so the next copy holds them. `stamp`: the saved bundle's, else it is read now.
    void onSaved(const edit::DirtyChunks& since = {}, std::uint32_t stamp = 0);
    // Another copy that may hold recordings the project names (the one a restore came from): each write takes from it
    // what it finds nowhere else, as a SAVE does. "" = none.
    void keepRecordingsFrom(std::filesystem::path copy) { recordingsFrom_ = std::move(copy); }

    bool busy() const noexcept { return copying_ || job_ != nullptr; } // taking a snapshot or writing it
    bool writing() const noexcept { return job_ != nullptr; }
    int writes() const noexcept { return writes_; }
    std::filesystem::path file() const { return fileFor(config_.folder, name_, bundle_.empty()); }
    // Where the copy of the project `name` is, `untitled` when it has no file.
    static std::filesystem::path fileFor(const std::filesystem::path& folder, const std::string& name, bool untitled);
    std::function<void(const base::Result<void>&)> onWritten; // message thread, after each write

    static std::optional<Header> readHeader(const std::filesystem::path& copy);
    // The CRC-32C of the bundle's manifest (0 when there is none): changes with every save that changes anything.
    static std::uint32_t stampOf(const std::filesystem::path& bundle);
    // The copy of `name` when it holds edits made on `bundle` as it is now. `before`: another path that the bundle had
    // when the copy was written. `saved`: where the bundle's saved state is when it cannot be read at its own place.
    static std::optional<std::filesystem::path> newerThan(const std::filesystem::path& folder, const std::string& name,
                                                          const std::filesystem::path& bundle,
                                                          const std::filesystem::path& before = {},
                                                          const std::filesystem::path& saved = {});

private:
    struct Job;
    bool unsaved() const noexcept;
    std::shared_ptr<Job> prepare();
    void finish();
    void stopCopying() noexcept;
    void discardCopy();

    edit::CommandBus& bus_;
    Config config_;
    edit::Subscription changes_;
    edit::DirtyChunks pending_ {}; // changed since the copy
    bool full_ = true;             // the copy must be written whole (none yet, or another project's)
    std::optional<double> pendingSinceMs_;
    std::string name_ = "untitled";
    std::filesystem::path bundle_;
    std::filesystem::path recordingsFrom_;
    std::string importTitle_;
    std::filesystem::path importFolder_;
    std::uint32_t base_ = 0;
    Protection protection_ {};
    ProjectCopy snapshot_; // before the job that reads it
    bool copying_ = false; // a copy is due: tick() takes its snapshot
    std::shared_ptr<Job> job_;
    bool enabled_ = true;
    int writes_ = 0;
};
} // namespace services::store
