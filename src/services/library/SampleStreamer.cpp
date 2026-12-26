#include "services/library/SampleStreamer.h"

#include "base/Log.h"
#include "base/os/Memory.h"
#include "base/os/Time.h"
#include "services/store/Pace.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <tuple>
#include <utility>

namespace services::library
{
namespace
{
constexpr std::uint32_t kMaxAhead = 256; // chunks: 8 MB for one part, however far it is pitched up
constexpr auto kChunk = dsp::SampleStream::kChunkBytes;
} // namespace

SampleStreamer::SampleStreamer(StreamScheduler& scheduler, Config config)
    : config_(config), scheduler_(&scheduler), feed_(std::make_shared<dsp::StreamFeed>(scheduler.wakeWord()))
{
    scheduler_->addClient(this);
}

SampleStreamer::SampleStreamer(const base::threads::ThreadMap& map, Config config) : config_(config)
{
    if (config_.thread)
    {
        ownScheduler_ = std::make_unique<StreamScheduler>(map);
        scheduler_ = ownScheduler_.get();
        feed_ = std::make_shared<dsp::StreamFeed>(scheduler_->wakeWord());
        scheduler_->addClient(this);
    }
    else
        feed_ = std::make_shared<dsp::StreamFeed>();
}

SampleStreamer::~SampleStreamer()
{
    quit_.store(true, std::memory_order_release);
    if (scheduler_ != nullptr)
        scheduler_->removeClient(this);
    feed_->noteQuit();
    ownScheduler_.reset();
}

base::Result<std::shared_ptr<dsp::SampleStream>> SampleStreamer::open(const std::filesystem::path& file,
                                                                      double bytesPerSecond)
{
    auto paged = base::os::PagedFile::open(file.string(), config_.mostOpen);
    if (! paged)
        return paged.error();
    const auto id = nextId_.fetch_add(1);
    auto stream = std::make_shared<dsp::SampleStream>(std::move(paged.value()), feed_, id);
    Entry entry;
    entry.stream = stream;
    entry.ahead = static_cast<std::uint32_t>(
        std::clamp(std::ceil(bytesPerSecond * config_.aheadSeconds / static_cast<double>(kChunk)), 1.0, 64.0));
    entry.wantedAt.assign(stream->chunks(), 0);
    entry.start.assign(stream->chunks(), false);
    {
        const std::lock_guard lock(inboxMutex_);
        inboxStreams_.emplace_back(id, std::move(entry));
    }
    feed_->wake();
    return stream;
}

bool SampleStreamer::tooManyOpen(const base::Error& error) noexcept { return error.code == ENOMEM || error.code == EMFILE; }

bool SampleStreamer::hasRoom(std::uint64_t bytes) const noexcept
{
    return bytes + base::os::PagedFile::openBytes() <= config_.mostOpen;
}

void SampleStreamer::setStarts(const std::vector<Start>& starts)
{
    std::vector<Chunk> chunks;
    std::unordered_map<std::uint32_t, std::vector<bool>> seen;
    const auto most = config_.startBytes / kChunk;
    for (const auto& s : starts)
    {
        const auto* b = s.buffer;
        if (b == nullptr || ! b->streamed() || b->frames <= 0)
            continue;
        const auto frame = static_cast<std::int64_t>(dsp::bytesPerSample(b->format) * b->channels);
        const auto first = static_cast<const std::byte*>(b->data[0]) - b->stream->data();
        const auto speed = static_cast<double>(std::clamp(s.speed, 1.0f, 8.0f));
        const auto length = std::max<std::int64_t>(1, std::llround(config_.startSeconds * speed * b->sampleRate));
        // A few frames more on both sides: what the interpolation and the stretchers read around a place.
        constexpr std::int64_t around = 64;
        const auto at = std::clamp<std::int64_t>(s.frame, 0, b->frames - 1);
        const auto from = std::max<std::int64_t>(0, at - (s.reverse ? length : around));
        const auto to = std::min(b->frames, at + (s.reverse ? around : length));
        auto& known = seen[b->stream->id()];
        known.resize(b->stream->chunks(), false);
        for (auto chunk = static_cast<std::size_t>(first + from * frame) / kChunk;
             chunk <= static_cast<std::size_t>(first + to * frame - 1) / kChunk && chunk < known.size() &&
             chunks.size() < most;
             ++chunk)
            if (! known[chunk])
            {
                known[chunk] = true;
                chunks.push_back({b->stream->id(), static_cast<std::uint32_t>(chunk)});
            }
    }
    if (chunks == lastStarts_)
        return;
    lastStarts_ = chunks;
    {
        const std::lock_guard lock(inboxMutex_);
        startsReady_.store(chunks.empty());
        inboxStarts_ = std::move(chunks);
    }
    feed_->wake();
}

void SampleStreamer::adoptInbox() noexcept
{
    std::vector<std::pair<std::uint32_t, Entry>> streams;
    std::optional<std::vector<Chunk>> starts;
    {
        const std::lock_guard lock(inboxMutex_);
        streams.swap(inboxStreams_);
        starts.swap(inboxStarts_);
    }
    for (auto& [id, entry] : streams)
        entries_.insert_or_assign(id, std::move(entry));
    for (auto it = entries_.begin(); it != entries_.end();)
    {
        if (! it->second.stream.expired())
        {
            ++it;
            continue;
        }
        heldChunks_.fetch_sub(it->second.held.size()); // the file is closed, and its memory with it
        it = entries_.erase(it);
    }
    if (starts)
    {
        for (auto& [id, entry] : entries_)
            std::fill(entry.start.begin(), entry.start.end(), false);
        starts_ = std::move(*starts);
        for (const auto& s : starts_)
            if (const auto e = entries_.find(s.stream); e != entries_.end() && s.chunk < e->second.start.size())
                e->second.start[s.chunk] = true;
        nextStart_ = 0;
    }
}

void SampleStreamer::adopt(std::int64_t nowMs) noexcept
{
    feed_->nextRound();
    adoptInbox();
    plan(nowMs);
    for (const auto& w : wants_)
        if (const auto e = entries_.find(w.at.stream); e != entries_.end() && w.at.chunk < e->second.wantedAt.size())
            e->second.wantedAt[w.at.chunk] = nowMs;
}

bool SampleStreamer::hasUrgent() const noexcept
{
    return feed_->lateMark() != seenLate_;
}

void SampleStreamer::evictForBudget(std::int64_t nowMs)
{
    // Prefer dropping the oldest held start chunk that has not been played recently.
    std::uint32_t bestStream = 0, bestChunk = 0;
    std::int64_t bestTime = nowMs + 1;
    bool found = false;
    for (const auto& [id, entry] : entries_)
    {
        const auto stream = entry.stream.lock();
        if (stream == nullptr)
            continue;
        for (const auto chunk : entry.held)
        {
            if (entry.wantedAt[chunk] >= nowMs)
                continue; // actively wanted this round
            const std::int64_t score = entry.start[chunk] ? entry.wantedAt[chunk] - 1'000'000 : entry.wantedAt[chunk];
            if (! found || score < bestTime)
            {
                found = true;
                bestTime = score;
                bestStream = id;
                bestChunk = chunk;
            }
        }
    }
    if (! found)
        return;
    auto& entry = entries_.at(bestStream);
    if (const auto stream = entry.stream.lock(); stream != nullptr)
    {
        stream->forget(bestChunk);
        leaving_.push_back({{bestStream, bestChunk}, nowMs});
    }
    std::erase(entry.held, bestChunk);
    heldChunks_.fetch_sub(1);
}

SampleStreamer::HoldResult SampleStreamer::hold(const Chunk& at, std::int64_t nowMs, bool allowEvict)
{
    const auto e = entries_.find(at.stream);
    if (e == entries_.end() || at.chunk >= e->second.wantedAt.size())
        return HoldResult::Failed;
    const auto stream = e->second.stream.lock();
    if (stream == nullptr)
        return HoldResult::Failed;
    e->second.wantedAt[at.chunk] = nowMs;
    std::erase_if(leaving_, [&](const Leaving& l) { return l.at == at; });
    if (stream->held(at.chunk))
        return HoldResult::AlreadyHeld;
    if (config_.maxHeldBytes > 0 && heldBytes() + kChunk > config_.maxHeldBytes)
    {
        if (! allowEvict)
            return HoldResult::Failed;
        evictForBudget(nowMs);
    }
    stream->hold(at.chunk);
    e->second.held.push_back(at.chunk);
    heldChunks_.fetch_add(1);
    return HoldResult::Loaded;
}

// What the chunks heard about in this round want around them, the nearest first.
void SampleStreamer::plan(std::int64_t nowMs)
{
    touched_.clear();
    wants_.clear();
    nextWant_ = 0;
    for (dsp::StreamFeed::Touch t; feed_->take(t);)
        touched_.push_back(t);
    if (touched_.empty())
        return;
    playedAt_ = nowMs;
    const auto key = [](const dsp::StreamFeed::Touch& t) { return std::tie(t.stream, t.chunk); };
    std::sort(touched_.begin(), touched_.end(), [&](const auto& a, const auto& b) { return key(a) < key(b); });
    for (std::size_t i = 0; i < touched_.size();)
    {
        const auto stream = touched_[i].stream, first = touched_[i].chunk;
        auto last = first;
        for (++i; i < touched_.size() && touched_[i].stream == stream && touched_[i].chunk <= last + 1; ++i)
            last = touched_[i].chunk;
        const auto e = entries_.find(stream);
        if (e == entries_.end())
            continue;
        const auto chunks = static_cast<std::uint32_t>(e->second.wantedAt.size());
        // Several chunks in one round: it is fast, and needs as many times more.
        const auto speed = std::max<std::uint32_t>(1, last - first);
        const auto ahead = std::min(kMaxAhead, e->second.ahead * speed);
        const auto want = [&](std::uint32_t distance, std::uint32_t chunk) {
            wants_.push_back({distance, {stream, chunk}});
        };
        for (auto chunk = first; chunk <= last && chunk < chunks; ++chunk)
            want(0, chunk);
        for (std::uint32_t d = 1; d <= ahead; ++d)
        {
            if (last + d < chunks)
                want(d, last + d);
            if (first >= d)
                want(d, first - d);
        }
    }
    std::stable_sort(wants_.begin(), wants_.end(), [](const Want& a, const Want& b) { return a.distance < b.distance; });
}

bool SampleStreamer::serveUrgent(std::int64_t nowMs) noexcept
{
    const auto late = feed_->lateMark();
    if (late == seenLate_)
        return false;
    seenLate_ = late;
    // Drain any new touches since adopt() without discarding already-planned wants_.
    std::vector<dsp::StreamFeed::Touch> fresh;
    for (dsp::StreamFeed::Touch t; feed_->take(t);)
        fresh.push_back(t);
    if (! fresh.empty())
    {
        for (const auto& t : fresh)
            touched_.push_back(t);
        const auto saved = std::move(wants_);
        wants_.clear();
        const auto key = [](const dsp::StreamFeed::Touch& t) { return std::tie(t.stream, t.chunk); };
        std::sort(fresh.begin(), fresh.end(), [&](const auto& a, const auto& b) { return key(a) < key(b); });
        for (std::size_t i = 0; i < fresh.size();)
        {
            const auto stream = fresh[i].stream, first = fresh[i].chunk;
            auto last = first;
            for (++i; i < fresh.size() && fresh[i].stream == stream && fresh[i].chunk <= last + 1; ++i)
                last = fresh[i].chunk;
            const auto e = entries_.find(stream);
            if (e == entries_.end())
                continue;
            const auto chunks = static_cast<std::uint32_t>(e->second.wantedAt.size());
            const auto speed = std::max<std::uint32_t>(1, last - first);
            const auto ahead = std::min(kMaxAhead, e->second.ahead * speed);
            for (auto chunk = first; chunk <= last && chunk < chunks; ++chunk)
                wants_.push_back({0, {stream, chunk}});
            for (std::uint32_t d = 1; d <= ahead; ++d)
            {
                if (last + d < chunks)
                    wants_.push_back({d, {stream, last + d}});
                if (first >= d)
                    wants_.push_back({d, {stream, first - d}});
            }
        }
        wants_.insert(wants_.end(), saved.begin(), saved.end());
        std::stable_sort(wants_.begin(), wants_.end(),
                         [](const Want& a, const Want& b) { return a.distance < b.distance; });
        nextWant_ = 0;
        for (const auto& w : wants_)
            if (const auto e = entries_.find(w.at.stream); e != entries_.end() && w.at.chunk < e->second.wantedAt.size())
                e->second.wantedAt[w.at.chunk] = nowMs;
    }
    bool did = false;
    for (const auto& w : wants_)
    {
        if (w.distance != 0)
            break;
        did = hold(w.at, nowMs, true) == HoldResult::Loaded || did;
        if (quit_.load(std::memory_order_acquire))
            break;
    }
    return did;
}

bool SampleStreamer::serveAhead(std::int64_t nowMs) noexcept
{
    while (nextWant_ < wants_.size())
    {
        const auto r = hold(wants_[nextWant_++].at, nowMs, true);
        if (r == HoldResult::Loaded)
        {
            store::Pace::point(kChunk);
            return true;
        }
    }
    return false;
}

bool SampleStreamer::servePrewarm(std::int64_t nowMs) noexcept
{
    if (nextStart_ >= starts_.size())
    {
        const std::lock_guard lock(inboxMutex_);
        if (! inboxStarts_)
            startsReady_.store(true);
        return false;
    }
    if (config_.keepSystemBytes > 0)
    {
        if (lastMemCheckMs_ < 0 || nowMs - lastMemCheckMs_ >= 250)
        {
            lastAvailMem_ = base::os::availableMemory();
            lastMemCheckMs_ = nowMs;
        }
        if (lastAvailMem_ != 0 && lastAvailMem_ < config_.keepSystemBytes)
            return false;
    }
    while (nextStart_ < starts_.size())
    {
        if (config_.maxHeldBytes > 0 && heldBytes() + kChunk > config_.maxHeldBytes)
        {
            nextStart_ = starts_.size();
            break;
        }
        const auto r = hold(starts_[nextStart_++], nowMs, false);
        if (r == HoldResult::Loaded)
        {
            store::Pace::point(kChunk);
            if (nextStart_ >= starts_.size())
            {
                const std::lock_guard lock(inboxMutex_);
                if (! inboxStarts_)
                    startsReady_.store(true);
            }
            return true;
        }
    }
    if (nextStart_ >= starts_.size())
    {
        const std::lock_guard lock(inboxMutex_);
        if (! inboxStarts_)
            startsReady_.store(true);
    }
    return false;
}

bool SampleStreamer::drop(std::int64_t nowMs)
{
    // First what left long enough ago, unless it is wanted again.
    std::erase_if(leaving_, [&](const Leaving& l) {
        if (nowMs - l.since < config_.graceMs)
            return false;
        if (const auto e = entries_.find(l.at.stream); e != entries_.end())
            if (const auto stream = e->second.stream.lock(); stream != nullptr && ! stream->held(l.at.chunk))
                stream->letGo(l.at.chunk);
        return true;
    });
    bool more = false;
    for (auto& [id, entry] : entries_)
    {
        const auto stream = entry.stream.lock();
        if (stream == nullptr)
            continue;
        const auto before = entry.held.size();
        std::erase_if(entry.held, [&](std::uint32_t chunk) {
            if (entry.start[chunk])
                return false;
            if (nowMs - entry.wantedAt[chunk] < config_.keepMs)
            {
                more = true;
                return false;
            }
            stream->forget(chunk);
            leaving_.push_back({{id, chunk}, nowMs});
            return true;
        });
        heldChunks_.fetch_sub(before - entry.held.size());
    }
    return more || ! leaving_.empty();
}

bool SampleStreamer::idleCleanup(std::int64_t nowMs) noexcept
{
    return drop(nowMs);
}

bool SampleStreamer::wantsPoll(std::int64_t nowMs) const noexcept
{
    return nowMs - playedAt_ < config_.keepMs;
}

bool SampleStreamer::cycle(std::int64_t nowMs)
{
    adopt(nowMs);
    seenLate_ = feed_->lateMark();
    const auto late = seenLate_;
    while (serveAhead(nowMs))
        if (feed_->lateMark() != late)
            return true;
    while (servePrewarm(nowMs))
        if (feed_->lateMark() != late)
            return true;
    const bool dropping = idleCleanup(nowMs);
    return dropping || wantsPoll(nowMs);
}
} // namespace services::library
