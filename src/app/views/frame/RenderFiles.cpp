#include "app/views/frame/RenderFiles.h"

#include "base/StickFolders.h"
#include "base/os/File.h"
#include "services/library/Locations.h"
#include "services/store/AtomicWriter.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <new>
#include <span>
#include <system_error>
#include <utility>

namespace app::frame
{
namespace rd = domain::render;
namespace fs = std::filesystem;

struct RenderFiles::Piece
{
    Piece(std::atomic<std::int64_t>& count, std::vector<float> l, std::vector<float> r)
        : waiting(count), left(std::move(l)), right(std::move(r)), frames(static_cast<std::int64_t>(left.size()))
    {
        waiting.fetch_add(frames, std::memory_order_relaxed);
    }
    ~Piece() { waiting.fetch_sub(frames, std::memory_order_relaxed); } // written or dropped
    Piece(const Piece&) = delete;
    Piece& operator= (const Piece&) = delete;

    std::atomic<std::int64_t>& waiting;
    std::vector<float> left, right;
    std::int64_t frames;
};

struct RenderFiles::Disk
{
    fs::path folder; // the files go there: on a stick by way of its open folder
    fs::path shown;  // the same folder as the screen and the project call it
    std::optional<Stick> stick;
    std::string project;
    rd::Job job;
    std::optional<base::Error> error;  // the first one
    std::unique_ptr<rd::WavStream> wav; // the file being written: gone before the stick's folder is let go
};

RenderFiles::RenderFiles(const base::threads::ThreadMap& threads)
    : thread_(std::make_unique<services::library::Workers>(threads, 1))
{
}

RenderFiles::~RenderFiles()
{
    batch_.fetch_add(1, std::memory_order_release); // what runs ends at its next look
}

// Work of this batch, in order. It is left out once the batch is closed, and so is its `done`.
void RenderFiles::run(std::function<void()> work, std::function<void()> done)
{
    const auto batch = batch_.load(std::memory_order_relaxed);
    std::function<void()> after;
    if (done)
        after = [this, batch, done = std::move(done)] {
            if (batch == batch_.load(std::memory_order_relaxed))
                done();
        };
    thread_->run(
        [this, batch, work = std::move(work)] {
            running_ = batch;
            if (dropped() || ! disk_)
                return;
            try
            {
                work();
            }
            catch (const std::bad_alloc&)
            {
                refuse({kNoMemory});
            }
        },
        std::move(after));
}

void RenderFiles::refuse(const base::Error& why)
{
    if (disk_ && ! disk_->error)
        disk_->error = why;
    refused_.store(running_, std::memory_order_release);
}

// The folder the files go to, there and ready.
base::Result<fs::path> RenderFiles::folder() const
{
    if (! disk_->stick)
        return disk_->folder;
    if (const auto there = openStick(disk_->stick->chosen); ! there)
        return there.error();
    if (const auto made = base::os::makeDirectories(disk_->folder.string()); ! made)
        return base::Error {"The USB stick has a file where the folder RenderedAudio goes", made.error().detail,
                            made.error().code == EEXIST || made.error().code == ENOTDIR ? 0 : made.error().code};
    return disk_->folder;
}

namespace
{
// Whether the disk that holds `folder` has room for `need` bytes. One that does not tell is left to refuse the writes.
base::Result<void> fitsOnDisk(fs::path folder, std::uint64_t need)
{
    std::error_code ec;
    while (! fs::exists(folder, ec) && folder.has_relative_path())
        folder = folder.parent_path();
    const auto free = base::os::freeBytes(folder.string());
    if (! free || need <= free.value())
        return {};
    char why[96];
    std::snprintf(why, sizeof why, "Not enough space: %llu MB needed, %llu MB free",
                  static_cast<unsigned long long>((need + (1u << 20) - 1) >> 20),
                  static_cast<unsigned long long>(free.value() >> 20));
    return base::Result<void>::failure(why);
}
} // namespace

void RenderFiles::begin(fs::path folder, std::uint64_t need, std::optional<Stick> stick)
{
    settled_.store(0, std::memory_order_relaxed);
    auto disk = std::make_shared<Disk>();
    disk->folder = disk->shown = std::move(folder);
    disk->stick = std::move(stick);
    thread_->run([this, disk] { disk_ = std::make_unique<Disk>(std::move(*disk)); });
    run([this, need] {
        if (disk_->stick)
        {
            const fs::path root = disk_->stick->folder.path();
            disk_->folder = base::stick::player(root, base::stick::kRenders);
            disk_->shown = disk_->stick->chosen.root / disk_->folder.lexically_relative(root);
        }
        if (const auto room = fitsOnDisk(disk_->folder, need); ! room)
            return refuse(room.error());
        services::store::StagedFile::removeLeftovers(disk_->folder, ".wav");
    });
}

void RenderFiles::open(std::string project, const rd::Job& job)
{
    run([this, project = std::move(project), job] {
        if (disk_->error)
            return;
        disk_->project = project;
        disk_->job = job;
        const auto there = folder();
        if (! there)
            return refuse(there.error());
        disk_->wav = std::make_unique<rd::WavStream>(rd::fileFor(there.value(), project, job), job.bitDepth, job.normalize);
        if (const auto& error = disk_->wav->error())
            refuse(*error);
    });
}

bool RenderFiles::add(std::vector<float> left, std::vector<float> right)
{
    if (refused())
        return false;
    run([this, piece = std::make_shared<Piece>(waiting_, std::move(left), std::move(right))] {
        constexpr std::size_t kPart = 1 << 14; // frames between two looks at whether the batch is still wanted
        if (disk_->error || ! disk_->wav)
            return;
        std::span<const float> l = piece->left, r = piece->right;
        while (! l.empty() && ! dropped())
        {
            const auto n = std::min(l.size(), kPart);
            if (! disk_->wav->add(l.first(n), r.first(n)))
                return refuse(*disk_->wav->error());
            l = l.subspan(n);
            r = r.subspan(n);
        }
    });
    return true;
}

void RenderFiles::finish(double sampleRate, bool identify, std::function<void(base::Result<Finished>)> done)
{
    settled_.store(0, std::memory_order_relaxed);
    auto result = std::make_shared<base::Result<Finished>>(base::Error {kNoMemory});
    run([this, result, sampleRate, identify] { *result = complete(sampleRate, identify); },
        [result, done = std::move(done)] { done(std::move(*result)); });
}

// The file, complete: on a stick it is on the medium, and that stick is still in, before the file counts as written.
base::Result<RenderFiles::Finished> RenderFiles::complete(double sampleRate, bool identify)
{
    const auto failed = [this](const base::Error& why) {
        refuse(why);
        return base::Result<Finished>(why);
    };
    const base::Error notWanted {"The render was cancelled"};
    auto& d = *disk_;
    if (d.error && ! d.wav)
        return failed(*d.error);
    const auto there = folder(); // first: a stick that was pulled out has a better reason than its write error
    if (! there)
        return failed(there.error());
    if (d.error)
        return failed(*d.error);
    while (d.wav->settle())
    {
        settled_.store(d.wav->settled(), std::memory_order_relaxed);
        if (dropped())
            return notWanted;
    }
    Finished out;
    if (const auto sealed = d.wav->seal(sampleRate); ! sealed)
        return failed(sealed.error());
    if (dropped())
        return notWanted;
    const auto file = rd::fileFor(there.value(), d.project, d.job);
    if (const auto written = d.wav->commit(file, sampleRate, out.peakDb); ! written)
        return failed(written.error());
    d.wav.reset();
    out.file = file;
    if (d.stick)
    {
        for (const auto& changed : {there.value().parent_path(), fs::path(d.stick->folder.path())}) // they may be new
            if (const auto synced = base::os::syncDirectory(changed.string()); ! synced)
                return failed(synced.error());
        if (const auto still = openStick(d.stick->chosen); ! still)
            return failed(still.error());
        out.file = d.shown / file.filename();
    }
    if (identify)
    {
        auto id = services::library::contentIdOfFile(out.file, [this] { return dropped(); });
        if (! id)
            return failed(id.error());
        out.contentId = std::move(id.value());
    }
    return out;
}

void RenderFiles::close()
{
    batch_.fetch_add(1, std::memory_order_release);
    thread_->run([this] { disk_.reset(); });
}

void RenderFiles::pump() { thread_->pump(); }
} // namespace app::frame
