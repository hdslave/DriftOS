#include "services/decks/DeckStreamer.h"

#include "base/Log.h"
#include "base/threads/Spawn.h"
#include "services/store/Pace.h"

#include <algorithm>
#include <chrono>

namespace services::decks
{
SongFeed::Need SongFeed::serve() noexcept
{
    std::int64_t frame = 0;
    std::uint32_t serial = 0;
    if (window_->asked(frame, serial))
    {
        frame = std::clamp<std::int64_t>(frame, 0, reader_->frames());
        const bool found = reader_->seek(frame);
        window_->restart(frame, serial);
        read_ = false;
        over_ = ! found;
        failed_.store(! found, std::memory_order_relaxed);
        if (! found)
            window_->finish();
    }
    if (over_)
        return Need::Nothing;
    // A quarter of the ring stays behind the playhead, so a short jump back needs no decoding.
    const auto most = window_->capacity() / 4 * 3;
    if (window_->ahead() >= most)
        return Need::Nothing;
    const auto chunk = std::min(kChunkFrames, window_->capacity() / 4); // (a test's small ring)
    if (! read_)
    {
        held_ = reader_->read(chunk, chunk_.data());
        read_ = true;
    }
    if (held_ > 0 && ! window_->append(chunk_.data(), held_))
        return Need::Nothing; // the reader went back just now: this chunk waits
    read_ = false;
    if (! analysed()) // (then its picture is there)
        windowScan_.take(reader_->position() - held_, chunk_.data(), held_);
    if (held_ < chunk)
    {
        if (! analysed())
            windowScan_.finish();
        // An MP3 may hold a little less than its header says; more than that missing is a file that broke off.
        const auto missing = static_cast<double>(reader_->frames() - reader_->position());
        failed_.store(missing > reader_->sampleRate(), std::memory_order_relaxed);
        over_ = true;
        window_->finish();
        return Need::Nothing;
    }
    return window_->ahead() < safe() ? Need::Now : Need::More;
}

std::int64_t SongFeed::safe() const noexcept
{
    return std::min(static_cast<std::int64_t>(DeckStreamer::kSafeSeconds * reader_->sampleRate()),
                    window_->capacity() / 8 * 3);
}

bool SongFeed::urgent() const noexcept
{
    std::int64_t frame = 0;
    std::uint32_t serial = 0;
    return window_->asked(frame, serial) || (! over_ && window_->ahead() < safe());
}

bool SongFeed::picture() noexcept
{
    if (whole_ == nullptr)
        return false;
    if (whole_->next(wholeScan_))
        return true;
    if (whole_->complete())
        analysed_.store(true, std::memory_order_release);
    whole_.reset(); // the end, or a file that cannot be read on: the window's reader says so
    return false;
}

DeckStreamer::~DeckStreamer()
{
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    thread_.join();
}

void DeckStreamer::add(std::shared_ptr<SongFeed> feed)
{
    {
        std::lock_guard lock(mutex_);
        feeds_.push_back(std::move(feed));
        ++version_;
    }
    wake_.notify_all();
    if (thread_.joinable())
        return;
    auto started = base::threads::spawn(map_, base::threads::Role::Stream, [this] { loop(); });
    if (started)
        thread_ = std::move(started.value());
    else
        APP_LOG_ERROR("decks", "no thread to decode songs: %s", started.error().message.c_str());
}

void DeckStreamer::remove(const SongFeed* feed)
{
    {
        std::lock_guard lock(mutex_);
        std::erase_if(feeds_, [feed](const auto& f) { return f.get() == feed; });
        ++version_;
    }
    wake_.notify_all();
}

void DeckStreamer::loop()
{
    using store::Pace;
    // Decoding for a window goes on several times as fast as the song plays, also with long rests.
    constexpr std::int64_t kWork = 300'000, kRest = 6'000'000; // ns
    Pace decode({.workNs = kWork, .restNs = kRest}), listen({.workNs = kWork, .restNs = kRest});
    Pace decodeLess({.workNs = kWork, .restNs = 2 * kRest}), listenLess({.workNs = kWork, .restNs = 10 * kRest});
    std::vector<std::shared_ptr<SongFeed>> feeds; // what this pass serves
    std::uint32_t seen = 0;
    bool idle = false;
    for (;;)
    {
        std::vector<std::shared_ptr<SongFeed>> gone; // released outside the lock: a window is large
        {
            std::unique_lock lock(mutex_);
            const auto changed = [&] { return stopping_ || version_ != seen; };
            if (! changed())
            {
                if (feeds.empty())
                    wake_.wait(lock, changed);
                else if (idle)
                    wake_.wait_for(lock, std::chrono::nanoseconds(kLookNs), changed);
            }
            if (stopping_)
                return;
            if (version_ != seen)
            {
                gone.swap(feeds);
                feeds = feeds_;
                seen = version_;
            }
        }
        const bool busy = load_.load(std::memory_order_relaxed) >= kBusyLoad;
        idle = true;
        for (const auto& feed : feeds)
        {
            auto& pace = busy ? decodeLess : decode;
            const Pace::Scope paced(pace);
            pace.hurry(feed->urgent());
            if (feed->serve() == SongFeed::Need::Nothing)
                continue;
            idle = false;
            pace.hurry(feed->urgent());
            Pace::rest();
        }
        if (! idle)
            continue;
        auto& pace = busy ? listenLess : listen;
        const Pace::Scope paced(pace);
        const auto rests = pace.rests();
        for (const auto& feed : feeds) // one song after the other
            while (pace.rests() == rests && feed->picture()) // … until it has rested: then the windows come first again
            {
                idle = false;
                Pace::point(static_cast<std::size_t>(SongListener::kChunkFrames) * 2 * sizeof(std::int16_t));
            }
    }
}
} // namespace services::decks
