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
    const bool cutOff = whole_->broken();
    whole_.reset();
    beats_.release();
    cutOff_.store(cutOff, std::memory_order_relaxed);
    if (! cutOff)
        analysed_.store(true, std::memory_order_release);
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
    constexpr Pace::Rate kRate {.workNs = 300'000, .restNs = 6'000'000}, kLess {.workNs = 300'000, .restNs = 12'000'000};
    constexpr int kBusyRests = 10; // of the listening, in a row
    std::vector<std::shared_ptr<SongFeed>> feeds; // what is served
    std::uint32_t seen = 0;
    const auto busy = [this] { return load_.load(std::memory_order_relaxed) >= kBusyLoad; };

    // The songs as they are now. False: it is over.
    const auto update = [&](bool wait, bool look) {
        std::vector<std::shared_ptr<SongFeed>> gone; // released outside the lock: a window is large
        std::unique_lock lock(mutex_);
        const auto changed = [&] { return stopping_ || version_ != seen; };
        if (wait && ! changed())
        {
            if (feeds.empty())
                wake_.wait(lock, changed);
            else if (look)
                wake_.wait_for(lock, std::chrono::nanoseconds(kLookNs), changed);
        }
        if (version_ != seen)
        {
            auto now = feeds_;
            gone.swap(feeds);
            feeds.swap(now);
            seen = version_;
        }
        return ! stopping_;
    };
    // One chunk for a song's window. False: it takes none.
    Pace decode(kRate), decodeLess(kLess);
    const auto serve = [&](SongFeed& feed) {
        auto& pace = busy() && feed.ample() ? decodeLess : decode;
        const Pace::Scope paced(pace);
        pace.hurry(feed.urgent());
        const auto rests = pace.rests();
        if (feed.serve() == SongFeed::Need::Nothing)
            return false;
        pace.hurry(feed.urgent());
        if (pace.rests() == rests)
            Pace::rest();
        return true;
    };
    bool stopped = false;
    int inARow = 0;
    Pace listen(kRate, [&] {
        stopped = stopped || ! update(false, false);
        listen.hurry(stopped); // what it is at has to end first
        for (bool more = ! stopped; more;)
        {
            more = false;
            for (const auto& feed : feeds)
                more = (feed->urgent() && serve(*feed)) || more;
        }
        inARow = busy() ? (inARow + 1) % kBusyRests : 0;
        return inARow != 0;
    });
    for (bool idle = false; ! stopped && update(true, idle);)
    {
        idle = true;
        for (const auto& feed : feeds)
            if (serve(*feed))
                idle = false;
        if (! idle)
            continue;
        const Pace::Scope paced(listen);
        const auto rests = listen.rests();
        for (std::size_t i = 0; i < feeds.size() && listen.rests() == rests; ++i) // one song after the other …
        {
            const auto feed = feeds[i]; // (a rest may take it off the list)
            while (! stopped && listen.rests() == rests && feed->picture()) // … until it has rested: windows come first
            {
                idle = false;
                Pace::point(static_cast<std::size_t>(SongListener::kChunkFrames) * 2 * sizeof(std::int16_t));
            }
        }
    }
}
} // namespace services::decks
