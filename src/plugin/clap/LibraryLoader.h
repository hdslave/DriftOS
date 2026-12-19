// Opens CLAP binaries on a background thread before the message thread creates their plug-ins, in three steps, so no
// step reaches the message thread or the audio thread as one long burst:
//
//   1. read  — the file is read through once (base::os::readThrough), into the page cache, at a pace: a binary of
//              `bytes` takes plannedMs() (bytes at Pace::bytesPerSecond, never longer than Pace::maxMs: a larger one
//              reads faster). Reading in pieces gives the kernel a chance to cache the data before the open.
//   2. open  — DsoRegistry::acquire(path, LockMode::Later): dlopen and clap_entry->init (CLAP lets init run on any
//              thread) can reuse cached pages. The loader's thread takes the message thread's
//              scheduling meanwhile (the Ui role where the app gives its own thread that role, else nice 0), so a
//              thread the plug-in starts in a constructor or in init inherits what it did when the message thread
//              opened the binary. The registry's lock is held meanwhile: a plug-in the message thread creates or
//              destroys then waits for the open, as it waits for one of its own.
//   3. lock  — when the app locked its memory at start (base::os::currentMemoryLocked), the binary's segments are
//              locked in pieces of Pace::lockChunkBytes with Pace::lockGapMs between them. This limits how many
//              pages each lock can populate and gives other threads a chance to run between locks.
//
// The message thread asks with request(path) every frame until the state is Ready or Failed, then creates the plug-in
// as before: DsoRegistry::acquire finds the binary loaded (a Failed one gives the registry's own remembered error, so
// the slot reports it as it always did). A binary the registry already holds is Ready at once. Binaries load one at
// a time in the order asked, an urgent one (the scenes that play) before the others.
//
// Thread: request() and state() on any non-real-time thread; the work runs on the loader's own thread (the Worker role
// of the ThreadMap: on the unit nice 10 on cores 0 and 2, clear of the audio core).
#pragma once

#include "plugin/clap/DsoRegistry.h"

#include "base/os/Thread.h"
#include "base/threads/ThreadMap.h"

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <string>

namespace plugin::clap
{
class LibraryLoader
{
public:
    struct Pace
    {
        // The read's pace: a 1 MiB binary takes 125 ms, a 3.6 MiB one 450 ms (0 = as fast as the storage gives it).
        std::uint64_t bytesPerSecond = 8ull << 20;
        // No binary takes longer than this to read for its pace (a 35 MiB one reads at 17.5 MiB/s to keep to it).
        std::uint32_t maxMs = 2000;
        std::size_t readChunkBytes = 256u << 10;
        // One mlock() each (0 = the whole segment at once, as DsoRegistry locks it).
        std::size_t lockChunkBytes = 2u << 20;
        std::uint32_t lockGapMs = 2; // between two lock pieces
    };
    enum class State : std::uint8_t
    {
        Unknown, // not asked for
        Queued,
        Loading,
        Ready,  // loaded and initialised, its segments locked (as far as the system let it)
        Failed, // it does not open: DsoRegistry::acquire gives why
    };
    // What a load did (for its log line and tests).
    struct Load
    {
        std::uint64_t bytes = 0;     // read through
        std::uint32_t plannedMs = 0; // the read's planned time (plannedMs())
        std::uint32_t readMs = 0, openMs = 0, lockMs = 0;
        std::size_t lockedBytes = 0, refusedBytes = 0;
        int lockPieces = 0;
    };

    // The read time a binary of `bytes` gets at `pace` (0 when unpaced).
    static std::uint32_t plannedMs(const Pace& pace, std::uint64_t bytes) noexcept;

    // `threads`: the scheduling of the loader's thread (its Worker role); null = the default map's (every role normal).
    LibraryLoader(DsoRegistry& registry, Pace pace, const base::threads::ThreadMap* threads = nullptr);
    ~LibraryLoader(); // stops a load in progress at its next piece and joins the thread
    LibraryLoader(const LibraryLoader&) = delete;
    LibraryLoader& operator= (const LibraryLoader&) = delete;

    // The binary's state; one not asked for yet is queued (Ready at once when the registry already holds it), an
    // urgent one ahead of the others not being loaded yet. Never waits for the loader's thread or the registry.
    State request(const std::string& path, bool urgent = false);
    State state(const std::string& path) const;
    std::optional<Load> load(const std::string& path) const; // once Ready or Failed
    const Pace& pace() const noexcept { return pace_; }

private:
    struct Entry
    {
        State state = State::Unknown;
        std::optional<Load> load;
    };
    void run();
    State loadOne(const std::string& path, Load& out);
    // Waits until `deadline` (steady_clock ns since its epoch); false when the loader is stopping.
    bool waitUntilNs(std::int64_t deadline);

    DsoRegistry& registry_;
    const Pace pace_;
    base::threads::ThreadMap map_;    // the loader's own scheduling: its Worker role
    base::threads::ThreadMap openAs_; // its Worker role = the message thread's scheduling, for step 2
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<std::string> queue_;
    std::map<std::string, Entry> entries_;
    bool stop_ = false;
    base::os::Thread thread_;
};
} // namespace plugin::clap
