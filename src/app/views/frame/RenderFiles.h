// The files of a RENDER AUDIO batch, written on a thread of their own. A drive can hold up whoever writes to it for
// seconds: a stick that tidies itself, a long file's last megabytes, a look at how much is free. Here the screen goes on
// meanwhile. The render itself stays on the message thread, where its plug-ins live: it hands over what it made (add())
// and pauses while the drive is behind(), so a slow one costs time and no memory.
//
//   begin ─▶ (open ─▶ add … ─▶ finish ─▶ its `done`) for each file ─▶ close
//
// Every call is the message thread's and none waits for the drive; `done` comes back in pump(). The first thing that goes
// wrong stops the batch: refused() is true from then on, and the next finish() tells what it was.
#pragma once

#include "app/views/frame/Exports.h"
#include "base/Result.h"
#include "base/os/File.h"
#include "base/threads/ThreadMap.h"
#include "domain/Render.h"
#include "services/library/Workers.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace app::frame
{
class RenderFiles
{
public:
    static constexpr const char* kNoMemory = "Not enough memory: remove samples or plug-ins from the project";
    static constexpr const char* kStickFolder = "Samples/RenderedAudio"; // where the boot stick has its renders too

    struct Stick
    {
        UsbStick chosen;
        base::os::OpenDirectory folder; // held open: no other stick can take its device number meanwhile
    };
    struct Finished
    {
        std::filesystem::path file; // as the screen and the project call it
        double peakDb = -120;
        std::string contentId; // when asked for
    };

    explicit RenderFiles(const base::threads::ThreadMap& threads); // the Worker role's scheduling
    ~RenderFiles();                                                // an unfinished file goes
    RenderFiles(const RenderFiles&) = delete;
    RenderFiles& operator= (const RenderFiles&) = delete;

    // A batch of `need` bytes into `folder`, on `stick` if there is one: the disk has to have room for them, and what
    // interrupted renders left in the folder goes.
    void begin(std::filesystem::path folder, std::uint64_t need, std::optional<Stick> stick = {});
    void open(std::string project, const domain::render::Job& job); // the next file; it gets its name in finish()
    bool add(std::vector<float> left, std::vector<float> right);    // false once refused
    bool behind() const noexcept { return waiting_.load(std::memory_order_relaxed) >= kMostWaiting; }
    bool refused() const noexcept { return refused_.load(std::memory_order_acquire) == batch_.load(std::memory_order_relaxed); }
    // The file is on the medium under its name before `done` has it. `identify`: with its content id.
    void finish(double sampleRate, bool identify, std::function<void(base::Result<Finished>)> done);
    float settled() const noexcept { return settled_.load(std::memory_order_relaxed); } // 0…1 of finish()'s NORMALIZE
    // The batch is over or not wanted any more: what waits is dropped, and an unfinished file goes. No `done` comes.
    void close();
    void pump();

private:
    static constexpr std::int64_t kMostWaiting = 1 << 19; // frames: 4 MB, 12 s of sound
    struct Piece;
    struct Disk;

    void run(std::function<void()> work, std::function<void()> done = {});
    void refuse(const base::Error& why);
    bool dropped() const noexcept { return running_ != batch_.load(std::memory_order_acquire); }
    base::Result<std::filesystem::path> folder() const;
    base::Result<Finished> complete(double sampleRate, bool identify);

    std::atomic<std::uint32_t> batch_ {1}, refused_ {0}; // the running batch's number; the last one that was refused
    std::atomic<std::int64_t> waiting_ {0};              // frames handed over and not written yet
    std::atomic<float> settled_ {0};
    std::uint32_t running_ = 0;    // the file thread's from here: the batch it works for
    std::unique_ptr<Disk> disk_;
    std::unique_ptr<services::library::Workers> thread_; // last: gone before what its work uses
};
} // namespace app::frame
