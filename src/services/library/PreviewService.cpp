// The BROWSE preview feed (PreviewService.h).
#include "services/library/PreviewService.h"

#include "base/os/Time.h"
#include "services/library/Decoder.h"
#include "services/library/Locations.h"

#include <algorithm>
#include <optional>
#include <system_error>

namespace services::library
{
namespace fs = std::filesystem;

namespace
{
bool isFile(const fs::path& p)
{
    std::error_code ec;
    return ! p.empty() && fs::is_regular_file(p, ec);
}
} // namespace

PreviewService::PreviewService(SamplePool& pool, Workers& workers, double engineRate, Clock clock)
    : pool_(pool), workers_(workers), rate_(engineRate), clock_(std::move(clock))
{
}

PreviewService::~PreviewService()
{
    *alive_ = false;
    supersede();
    // Buffers the engine still holds are released by it later; only spent ones are freed here.
    for (const auto* b : owned_)
        if (b->refs.load(std::memory_order_acquire) == 0)
            dsp::freeSampleBuffer(b);
}

double PreviewService::now() const
{
    return clock_ ? clock_() : static_cast<double>(base::os::monotonicNs()) / 1.0e6;
}

struct PreviewService::Read
{
    std::string path;
    std::atomic<bool> cancel {false};
    std::optional<base::Result<DecodedAudio>> decoded;
};

bool PreviewService::loadingFrom(std::string_view root) const noexcept
{
    for (const auto& read : reads_)
        if (sampleUnderRoot(read->path, root))
            return true;
    return false;
}

void PreviewService::supersede() noexcept
{
    if (! reads_.empty()) // only the newest request can still play
        reads_.back()->cancel.store(true);
}

void PreviewService::focus(const fs::path& file)
{
    if (file == focused_ && pending_)
        return;
    focused_ = file;
    supersede();
    pending_ = enabled_ && isFile(file);
    focusAt_ = now();
    if (! pending_ && ! playing_.empty())
        stop(); // focus on a folder or a missing file: moving away stops the old preview
}

void PreviewService::setEnabled(bool on)
{
    if (on == enabled_)
        return;
    enabled_ = on;
    if (! on)
    {
        stop();
        return;
    }
    if (isFile(focused_))
    {
        pending_ = false;
        start(focused_); // LIB-011: switching on plays the focused file once, at once
    }
}

void PreviewService::stop()
{
    supersede();
    pending_ = false;
    playing_.clear();
    if (onPlay)
        onPlay(nullptr);
}

void PreviewService::tick()
{
    if (pending_ && now() - focusAt_ >= kDebounceMs)
    {
        pending_ = false;
        start(focused_);
    }
    std::erase_if(owned_, [](const dsp::SampleBuffer* b) {
        if (b->refs.load(std::memory_order_acquire) != 0)
            return false;
        dsp::freeSampleBuffer(b);
        return true;
    });
}

void PreviewService::publish(const fs::path& file, const dsp::SampleBuffer* buffer)
{
    if (onPlay && onPlay(buffer))
        playing_ = file;
}

void PreviewService::playClip(const fs::path& file, SampleBufferPtr clip)
{
    if (! clip)
        return;
    supersede();
    pending_ = false;
    const auto* buffer = clip.get();
    owned_.push_back(buffer);
    clip.release();
    publish(file, buffer);
}

bool PreviewService::audition(const fs::path& file, const dsp::SampleBuffer* buffer, std::int64_t from, std::int64_t to,
                              bool loop, bool restart)
{
    if (buffer == nullptr || ! onAudition)
        return false;
    if (restart) // a moved edge leaves a preview on its way alone
    {
        supersede();
        pending_ = false;
    }
    if (! onAudition(buffer, from, to, loop, restart))
        return false;
    if (restart)
        playing_ = file;
    return true;
}

void PreviewService::start(const fs::path& file)
{
    if (const dsp::SampleBuffer* resident = pool_.find(file, rate_))
    {
        publish(file, resident);
        return;
    }
    auto read = std::make_shared<Read>();
    read->path = file.lexically_normal().string();
    reads_.push_back(read);
    std::weak_ptr<bool> alive = alive_;
    workers_.run(
        [file, rate = rate_, read] {
            if (read->cancel.load())
                return;
            DecodeReport report;
            DecodeOptions options;
            options.maxSeconds = kMaxSeconds;
            options.cancel = &read->cancel;
            options.limitBytes = kLimitBytes;
            read->decoded.emplace(Decoder::decode(file, rate, report, options));
        },
        [this, alive, file, read] {
            if (alive.expired())
                return;
            std::erase(reads_, read);
            if (read->cancel.load() || ! read->decoded)
                return; // a superseded buffer was never published
            auto& r = *read->decoded;
            if (! r)
            {
                if (onError)
                    onError(r.error());
                return;
            }
            playClip(file, std::move(r.value().buffer));
        });
}
} // namespace services::library
