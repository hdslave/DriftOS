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
    if (held_ < chunk || reader_->broken())
    {
        if (! analysed())
            windowScan_.finish();
        // An MP3 may hold a little less than its header says; more than that missing is a file that broke off.
        const auto missing = static_cast<double>(reader_->frames() - reader_->position());
        failed_.store(reader_->broken() || missing > reader_->sampleRate(), std::memory_order_relaxed);
        over_ = true;
        window_->finish();
        return Need::Nothing;
    }
    return window_->playableAhead() < safeFrames_ ? Need::Now : Need::More;
}

std::int64_t SongFeed::reserveFrames() const noexcept
{
    return std::min(static_cast<std::int64_t>(DeckStreamer::kSafeSeconds * reader_->sampleRate()),
                    window_->capacity() / 8 * 3);
}

bool SongFeed::urgent() const noexcept
{
    std::int64_t frame = 0;
    std::uint32_t serial = 0;
    return window_->asked(frame, serial) || (! over_ && window_->playableAhead() < safeFrames_ &&
                                               window_->ahead() < window_->capacity() / 4 * 3);
}

bool SongFeed::picture() noexcept
{
    if (whole_ == nullptr)
        return false;
    if (whole_->next(wholeScan_))
    {
        scanned_ += SongListener::kChunkFrames;
        return true;
    }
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
    const auto n = active_.size();
    if (n == 0)
        return false;
    // Filling all four long windows can consume every paced pass. Once each deck has its
    // safety margin, share the same budget with one cue chunk per two read-ahead chunks.
    // Urgent refills still preempt both, even under sustained seek activity.
    if (aheadChunks_ >= 2)
    {
        aheadChunks_ = 0;
        if (! hasUrgent())
        {
            if (servePrewarm(nowMs))
                return true;
            // New songs would otherwise wait for all four 35-second windows before the first
            // grid estimate. Use only spare paced turns, never the busy or urgent budget.
            if (scheduler_->audioLoad() < kBusyLoad &&
                std::ranges::all_of(active_, [](const auto& f) { return f->buffered(); }) &&
                pictureChunk(true))
                return true;
        }
    }
    const auto start = aheadCursor_ % n;
    // Recover a recently sought deck's three-second reserve before adding
    // surplus to the other windows. A pinned loop may have no writable room,
    // so fall through to the other decks if no short window can make progress.
    for (bool surplus : {false, true})
    {
        for (std::size_t k = 0; k < n; ++k)
        {
            const auto idx = (start + k) % n;
            auto& feed = *active_[idx];
            if ((! surplus && feed.buffered()) || feed.serve() == SongFeed::Need::Nothing)
                continue;
            aheadCursor_ = (idx + 1) % n;
            ++aheadChunks_;
            store::Pace::point(static_cast<std::size_t>(SongFeed::kChunkFrames) * 2 * sizeof(std::int16_t));
            return true;
        }
    }
    return false;
}

bool DeckStreamer::servePrewarm(std::int64_t nowMs) noexcept
{
    (void) nowMs;
    // A deck with all sixteen hot cues must not monopolise the cache work.
    const auto n = active_.size();
    for (std::size_t k = 0; k < n; ++k)
    {
        const auto idx = (cueCursor_ + k) % n;
        if (active_[idx]->prewarmCue())
        {
            cueCursor_ = (idx + 1) % n;
            return true;
        }
    }
    return false;
}

bool DeckStreamer::serveBackground(std::int64_t nowMs) noexcept
{
    (void) nowMs;
    // A late period latches the load above one until the audio thread recovers.
    // Keep serving playback and cue data, but leave the whole-song reader parked.
    if (scheduler_->audioLoad() >= 1.0f)
        return false;
    return pictureChunk(false);
}

bool DeckStreamer::pictureChunk(bool introOnly) noexcept
{
    // Give every song a chance to find its grid before the longest one finishes scanning.
    const auto n = active_.size();
    for (std::size_t k = 0; k < n; ++k)
    {
        const auto idx = (pictureCursor_ + k) % n;
        if ((! introOnly || active_[idx]->needsIntro()) && active_[idx]->picture())
        {
            pictureCursor_ = (idx + 1) % n;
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
