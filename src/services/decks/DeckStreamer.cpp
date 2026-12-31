#include "services/decks/DeckStreamer.h"

#include "services/store/Pace.h"

#include <algorithm>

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
    return window_->playableAhead() < safe() ? Need::Now : Need::More;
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
    // (A loop keeps its beginning: with a long one the window can be full before the margin is there.)
    return window_->asked(frame, serial) ||
           (! over_ && window_->playableAhead() < safe() && window_->ahead() < window_->capacity() / 4 * 3);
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

void SongFeed::setCues(std::int64_t mainCue, const std::array<std::int64_t, base::kPads>& hotCues) noexcept
{
    std::lock_guard lock(cueMutex_);
    desiredCues_[0] = mainCue >= 0 ? mainCue : -1;
    for (int i = 0; i < base::kPads; ++i)
        desiredCues_[static_cast<std::size_t>(i + 1)] =
            hotCues[static_cast<std::size_t>(i)] >= 0 ? hotCues[static_cast<std::size_t>(i)] : -1;
    cueGen_.fetch_add(1, std::memory_order_release);
}

bool SongFeed::prewarmCue() noexcept
{
    // Once synchronized, avoid the cue lock and all 17 comparisons per
    // deck on every read-ahead pass. Only the stream thread marks work done.
    if (cueGen_.load(std::memory_order_acquire) == cueDoneGen_)
        return false;
    std::array<std::int64_t, dsp::CueCache::kMaxSlots> desired;
    std::uint32_t gen = 0;
    {
        std::lock_guard lock(cueMutex_);
        desired = desiredCues_;
        gen = cueGen_.load(std::memory_order_relaxed);
    }
    if (gen != cueSeenGen_)
    {
        cueSeenGen_ = gen;
        cueSlot_ = -1;
        cueFilled_ = 0;
    }

    int slot = -1;
    for (int s = 0; s < dsp::CueCache::kMaxSlots; ++s)
    {
        const auto idx = static_cast<std::size_t>(s);
        if (cachedCues_[idx] == desired[idx])
            continue;
        if (desired[idx] < 0 || desired[idx] >= frames())
        {
            cueCache_->clear(s);
            cachedCues_[idx] = desired[idx];
            if (cueSlot_ == s)
            {
                cueSlot_ = -1;
                cueFilled_ = 0;
            }
            continue;
        }
        slot = s;
        break;
    }

    if (slot < 0)
    {
        cueReader_.reset();
        cueBuf_.clear();
        cueBuf_.shrink_to_fit();
        cueSlot_ = -1;
        cueFilled_ = 0;
        cueDoneGen_ = gen;
        return false;
    }

    if (cueReader_ == nullptr)
    {
        try
        {
            cueReader_ = reader_->cueReader();
        }
        catch (const std::bad_alloc&)
        {
            // The main stream still plays when there is no room for a second decoder.
        }
        if (! cueReader_)
        {
            cueDoneGen_ = gen; // retry when the cue list changes
            return false;
        }
    }

    const auto idx = static_cast<std::size_t>(slot);
    if (cueSlot_ != slot)
    {
        const auto start = std::max<std::int64_t>(0, desired[idx] - kCuePreTaps);
        const int target = static_cast<int>(std::min<std::int64_t>(dsp::CueCache::kSlotFrames, frames() - start));
        if (target <= 0 || ! cueReader_->seek(start))
        {
            cueCache_->clear(slot);
            cachedCues_[idx] = desired[idx];
            cueSlot_ = -1;
            cueFilled_ = 0;
            return true;
        }
        cueSlot_ = slot;
        cueStart_ = start;
        cueTarget_ = target;
        cueFilled_ = 0;
        try
        {
            cueBuf_.resize(static_cast<std::size_t>(dsp::CueCache::kSlotFrames) * 2);
        }
        catch (const std::bad_alloc&)
        {
            cueDoneGen_ = gen; // retry when the cue list changes
            cueSlot_ = -1;
            cueFilled_ = 0;
            return false;
        }
    }

    const auto want = std::min<std::int64_t>(kChunkFrames, cueTarget_ - cueFilled_);
    const auto got = cueReader_->read(want, cueBuf_.data() + static_cast<std::size_t>(cueFilled_) * 2);
    store::Pace::point(static_cast<std::size_t>(std::max<std::int64_t>(0, got)) * 2 * sizeof(std::int16_t));
    if (got > 0)
        cueFilled_ += static_cast<int>(got);
    if (cueFilled_ >= cueTarget_ || got < want)
    {
        if (cueFilled_ > 0)
            cueCache_->write(slot, cueStart_, cueBuf_.data(), cueFilled_);
        else
            cueCache_->clear(slot);
        cachedCues_[idx] = desired[idx];
        cueSlot_ = -1;
        cueFilled_ = 0;
    }
    return true;
}

DeckStreamer::DeckStreamer(library::StreamScheduler& scheduler) : scheduler_(&scheduler)
{
    scheduler_->addClient(this);
}

DeckStreamer::DeckStreamer(const base::threads::ThreadMap& map)
    : ownScheduler_(std::make_unique<library::StreamScheduler>(map)), scheduler_(ownScheduler_.get())
{
    scheduler_->addClient(this);
}

DeckStreamer::~DeckStreamer()
{
    scheduler_->removeClient(this);
    ownScheduler_.reset();
}

void DeckStreamer::add(std::shared_ptr<SongFeed> feed)
{
    if (feed == nullptr)
        return;
    {
        std::lock_guard lock(mutex_);
        feeds_.push_back(std::move(feed));
        ++version_;
    }
    scheduler_->wake();
}

void DeckStreamer::remove(const SongFeed* feed)
{
    {
        std::lock_guard lock(mutex_);
        std::erase_if(feeds_, [feed](const auto& f) { return f.get() == feed; });
        ++version_;
    }
    scheduler_->wake();
}

void DeckStreamer::adopt(std::int64_t nowMs) noexcept
{
    (void) nowMs;
    std::vector<std::shared_ptr<SongFeed>> gone; // released outside the lock: a window is large
    std::lock_guard lock(mutex_);
    if (version_ != seen_)
    {
        auto now = feeds_;
        gone.swap(active_);
        active_.swap(now);
        seen_ = version_;
    }
}

bool DeckStreamer::hasUrgent() const noexcept
{
    for (const auto& feed : active_)
        if (feed->urgent())
            return true;
    return false;
}

bool DeckStreamer::serveUrgent(std::int64_t nowMs) noexcept
{
    (void) nowMs;
    const auto n = active_.size();
    if (n == 0)
        return false;
    const auto start = urgentCursor_ % n;
    for (std::size_t k = 0; k < n; ++k)
    {
        const auto idx = (start + k) % n;
        auto& feed = *active_[idx];
        if (! feed.urgent())
            continue;
        std::int64_t frame = 0;
        std::uint32_t serial = 0;
        const bool wasAsked = feed.window().asked(frame, serial);
        const auto need = feed.serve();
        urgentCursor_ = (idx + 1) % n;
        return wasAsked || need != SongFeed::Need::Nothing || ! feed.urgent();
    }
    return false;
}

bool DeckStreamer::serveAhead(std::int64_t nowMs) noexcept
{
    (void) nowMs;
    const auto n = active_.size();
    if (n == 0)
        return false;
    const auto start = aheadCursor_ % n;
    for (std::size_t k = 0; k < n; ++k)
    {
        const auto idx = (start + k) % n;
        auto& feed = *active_[idx];
        if (feed.serve() == SongFeed::Need::Nothing)
            continue;
        aheadCursor_ = (idx + 1) % n;
        store::Pace::point(static_cast<std::size_t>(SongFeed::kChunkFrames) * 2 * sizeof(std::int16_t));
        return true;
    }
    return false;
}

bool DeckStreamer::servePrewarm(std::int64_t nowMs) noexcept
{
    (void) nowMs;
    for (const auto& feed : active_)
        if (feed->prewarmCue())
            return true;
    return false;
}

bool DeckStreamer::serveBackground(std::int64_t nowMs) noexcept
{
    (void) nowMs;
    for (const auto& feed : active_)
    {
        if (feed->picture())
        {
            store::Pace::point(static_cast<std::size_t>(SongListener::kChunkFrames) * 2 * sizeof(std::int16_t));
            return true;
        }
    }
    return false;
}

bool DeckStreamer::wantsPoll(std::int64_t nowMs) const noexcept
{
    (void) nowMs;
    return ! active_.empty();
}
} // namespace services::decks
