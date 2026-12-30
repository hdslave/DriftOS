// The sample pool (SamplePool.h).
#include "services/library/SamplePool.h"

#include "base/Log.h"
#include "base/os/File.h"
#include "base/os/Memory.h"
#include "dsp/SampleStream.h"
#include "services/interop/sp16/StockDisk.h"
#include "services/library/Decoder.h"
#include "services/library/Locations.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

namespace services::library
{
namespace fs = std::filesystem;
using base::Result;

struct SamplePool::Job
{
    // in
    fs::path file;
    bool needContentId = false, reload = false, idOnly = false;
    double engineRate = 44100;
    std::int64_t limitBytes = 0;
    LongSamples* longSamples = nullptr;
    fs::file_time_type previousModified {};
    std::int64_t previousSize = -1;
    std::atomic<float> fraction {0.0f};
    std::atomic<bool> cancel {false};
    std::shared_ptr<std::atomic<std::int64_t>> inFlightTotal;
    std::atomic<std::int64_t> reserved {0};
    bool loadAnyway = false; // into memory, if it cannot play from the drive for now
    bool displaced = false; // message thread only
    bool waiting = false;   // the same: for other long samples to close (retryWaiting)
    // out
    bool unchanged = false;
    bool tooManyOpen = false; // nothing was loaded: it can play from the drive once other long samples are closed
    std::optional<base::Error> error;
    SampleBufferPtr buffer;
    std::shared_ptr<const Overview> overview;
    LoadInfo info;
    fs::file_time_type modified {};
    std::int64_t size = 0;

    void releaseReserved() noexcept
    {
        const auto bytes = reserved.exchange(0, std::memory_order_relaxed);
        if (bytes > 0 && inFlightTotal != nullptr)
            inFlightTotal->fetch_sub(bytes, std::memory_order_relaxed);
    }
    ~Job() { releaseReserved(); }

    void run()
    {
        info.file = file;
        std::error_code ec;
        if (! fs::is_regular_file(file, ec))
        {
            error = base::Error {kNotFound, file.string()};
            return;
        }
        modified = fs::last_write_time(file, ec);
        size = static_cast<std::int64_t>(fs::file_size(file, ec));
        if (reload && modified == previousModified && size == previousSize)
        {
            unchanged = true;
            return;
        }
        if (needContentId)
        {
            auto id = contentIdOfFile(file);
            if (! id)
            {
                error = id.error();
                return;
            }
            info.contentId = id.value();
        }
        if (idOnly)
            return;
        readSidecar();
        DecodeReport report;
        DecodeOptions options;
        options.limitBytes = limitBytes;
        options.cancel = &cancel;
        options.progress = &fraction;
        std::optional<Result<DecodedAudio>> fromDrive;
        if (longSamples != nullptr)
            fromDrive = longSamples->open(file, engineRate, report, options);
        if (! fromDrive && report.tooManyOpen)
        {
            if (! loadAnyway)
            {
                tooManyOpen = true;
                return;
            }
            APP_LOG_WARN("samples", "%s does not play from the drive: too many long samples are open",
                         file.filename().string().c_str());
        }
        if (! fromDrive)
        {
            report = {};
            if (inFlightTotal != nullptr)
            {
                const auto est = std::min<std::int64_t>(limitBytes, std::max<std::int64_t>(0, size));
                if (est > 0)
                {
                    reserved.store(est, std::memory_order_relaxed);
                    inFlightTotal->fetch_add(est, std::memory_order_relaxed);
                }
            }
        }
        auto decoded = fromDrive ? std::move(*fromDrive) : Decoder::decode(file, engineRate, report, options);
        if (! decoded)
        {
            releaseReserved();
            error = decoded.error();
            return;
        }
        info.source = report.source;
        info.notes = report.notes;
        info.resampled = report.resampled;
        info.mixedDown = report.mixedDown;
        info.truncated = report.truncated;
        info.longSample = report.longSample;
        info.loopStart = decoded.value().loopStart;
        info.loopEnd = decoded.value().loopEnd;
        buffer = std::move(decoded.value().buffer);
        overview = std::make_shared<const Overview>(Overview::build(*buffer));
    }

    // The stock "<sample>.dat" (SampleAdjunctData: bars, BPM), when present and readable.
    void readSidecar()
    {
        const auto dat = interop::sp16::sampleSidecar(file);
        if (dat.empty())
            return;
        auto bytes = base::os::readFile(dat.string(), interop::sp16::kMaxWavDatBytes + 1);
        if (! bytes)
            return;
        if (auto parsed = interop::sp16::parseWavDat(bytes.value()))
        {
            info.sidecarBpm = parsed.value().bpm > 0 ? parsed.value().bpm : 0.0;
            info.sidecarBars = parsed.value().bar > 0 ? parsed.value().bar : 0.0;
        }
    }
};

Overview Overview::build(const dsp::SampleBuffer& b, int channel)
{
    Overview o;
    if (b.frames <= 0)
        return o;
    Level level;
    std::int64_t finest = kFinestBin;
    while (b.streamed() && b.frames / finest >= kMostBins)
        finest *= 4;
    level.framesPerBin = finest;
    const std::int64_t bins = (b.frames + finest - 1) / finest;
    level.min.assign(static_cast<std::size_t>(bins), 0.0f);
    level.max.assign(static_cast<std::size_t>(bins), 0.0f);
    level.power.assign(static_cast<std::size_t>(bins), 0.0f);
    std::int64_t lastDropFrame = 0;
    const std::int64_t dropEveryFrames = b.streamed() ? (4ll << 20) / std::max<std::int64_t>(1, static_cast<std::int64_t>(dsp::bytesPerSample(b.format)) * b.channels) : 0;
    for (std::int64_t bin = 0; bin < bins; ++bin)
    {
        float lo = std::numeric_limits<float>::max(), hi = std::numeric_limits<float>::lowest();
        double sum = 0;
        const std::int64_t begin = bin * finest, end = std::min(b.frames, begin + finest);
        dsp::visitChannels(b, [&](const auto* left, const auto* right) {
            for (int c = 0; c < b.channels; ++c)
            {
                if (channel >= 0 && c != channel)
                    continue;
                const auto* x = c == 0 ? left : right;
                for (std::int64_t i = begin; i < end; ++i)
                {
                    const float v = dsp::toFloat(x[i]);
                    lo = std::min(lo, v), hi = std::max(hi, v);
                    sum += static_cast<double>(v) * static_cast<double>(v);
                }
            }
        });
        level.min[static_cast<std::size_t>(bin)] = lo;
        level.max[static_cast<std::size_t>(bin)] = hi;
        const int counted = channel >= 0 ? 1 : std::max(1, static_cast<int>(b.channels));
        level.power[static_cast<std::size_t>(bin)] = static_cast<float>(sum / static_cast<double>((end - begin) * counted));
        if (b.streamed() && dropEveryFrames > 0 && end - lastDropFrame >= dropEveryFrames)
        {
            const auto frameBytes = static_cast<std::size_t>(dsp::bytesPerSample(b.format) * b.channels);
            const auto baseOff = static_cast<std::size_t>(static_cast<const std::byte*>(b.data[0]) - b.stream->data());
            const auto startOff = baseOff + static_cast<std::size_t>(lastDropFrame) * frameBytes;
            const auto endOff = baseOff + static_cast<std::size_t>(end) * frameBytes;
            const auto c0 = startOff / dsp::SampleStream::kChunkBytes;
            const auto c1 = (endOff - 1) / dsp::SampleStream::kChunkBytes;
            for (auto c = c0; c <= c1 && c < b.stream->chunks(); ++c)
                if (! b.stream->held(static_cast<std::uint32_t>(c)))
                    b.stream->adviseDontNeed(c * dsp::SampleStream::kChunkBytes, dsp::SampleStream::kChunkBytes);
            lastDropFrame = end;
        }
    }
    if (b.streamed() && b.frames > lastDropFrame)
    {
        const auto frameBytes = static_cast<std::size_t>(dsp::bytesPerSample(b.format) * b.channels);
        const auto baseOff = static_cast<std::size_t>(static_cast<const std::byte*>(b.data[0]) - b.stream->data());
        const auto startOff = baseOff + static_cast<std::size_t>(lastDropFrame) * frameBytes;
        const auto endOff = baseOff + static_cast<std::size_t>(b.frames) * frameBytes;
        const auto c0 = startOff / dsp::SampleStream::kChunkBytes;
        const auto c1 = (endOff - 1) / dsp::SampleStream::kChunkBytes;
        for (auto c = c0; c <= c1 && c < b.stream->chunks(); ++c)
            if (! b.stream->held(static_cast<std::uint32_t>(c)))
                b.stream->adviseDontNeed(c * dsp::SampleStream::kChunkBytes, dsp::SampleStream::kChunkBytes);
    }
    o.levels.push_back(std::move(level));
    while (o.levels.back().min.size() > 1)
    {
        const Level& prev = o.levels.back();
        Level next;
        next.framesPerBin = prev.framesPerBin * 4;
        const std::size_t n = (prev.min.size() + 3) / 4;
        next.min.resize(n), next.max.resize(n), next.power.resize(n);
        for (std::size_t i = 0; i < n; ++i)
        {
            const auto a = static_cast<std::ptrdiff_t>(i * 4);
            const auto e = static_cast<std::ptrdiff_t>(std::min(prev.min.size(), i * 4 + 4));
            next.min[i] = *std::min_element(prev.min.begin() + a, prev.min.begin() + e);
            next.max[i] = *std::max_element(prev.max.begin() + a, prev.max.begin() + e);
            double sum = 0, frames = 0; // the children's mean squares weighted by their frames (the last may be short)
            for (auto k = a; k < e; ++k)
            {
                const auto first = static_cast<std::int64_t>(k) * prev.framesPerBin;
                const auto count = static_cast<double>(std::min(prev.framesPerBin, b.frames - first));
                sum += static_cast<double>(prev.power[static_cast<std::size_t>(k)]) * count;
                frames += count;
            }
            next.power[i] = frames > 0 ? static_cast<float>(sum / frames) : 0.0f;
        }
        o.levels.push_back(std::move(next));
    }
    return o;
}

std::size_t Overview::bytes() const noexcept
{
    std::size_t values = 0;
    for (const auto& l : levels)
        values += l.min.size() + l.max.size() + l.power.size();
    return values * sizeof(float);
}

std::int64_t SamplePool::defaultLimitBytes() noexcept
{
    return sizeof(void*) < 8 ? (512ll << 20) : (4ll << 30); // the unit (32-bit, RAM shared with everything else)
}

std::int64_t SamplePool::defaultKeepSystemBytes() noexcept
{
    return sizeof(void*) < 8 ? (96ll << 20) : 0; // reserve OS/UI/plugin/package headroom on the SP-16
}

std::int64_t SamplePool::availableBytes() const
{
    const auto cached = cachedBytes();
    const auto held = config_.longSamples != nullptr ? static_cast<std::int64_t>(config_.longSamples->heldBytes()) : 0;
    const auto poolAvail = limitBytes() - residentBytes() - inFlightBytes_->load(std::memory_order_relaxed) - held + cached;
    if (config_.keepSystemBytes > 0)
        if (const auto osAvail = base::os::availableMemory(); osAvail != 0)
        {
            const auto osCap = std::max<std::int64_t>(0, static_cast<std::int64_t>(osAvail) - config_.keepSystemBytes + cached);
            return std::min(poolAvail, osCap);
        }
    return poolAvail;
}

SamplePool::SamplePool(Workers& workers, Config config) : workers_(workers), config_(config) {}

SamplePool::~SamplePool()
{
    *alive_ = false;
    for (auto& [h, e] : buffers_)
        if (h->refs.load(std::memory_order_acquire) == 0)
            dsp::freeSampleBuffer(h);
}

SamplePool::Key SamplePool::keyOf(const fs::path& file, double rate)
{
    return {file.lexically_normal().string(), std::llround(rate * 1000.0)};
}

void SamplePool::later(std::function<void()> fn)
{
    std::weak_ptr<bool> alive = alive_;
    workers_.post([alive, fn = std::move(fn)] {
        if (! alive.expired())
            fn();
    });
}

SamplePool::RequestId SamplePool::request(Request r, Done done)
{
    const RequestId id = nextId_++;
    enqueue(id, r, std::move(done));
    return id;
}

void SamplePool::enqueue(RequestId id, const Request& r, Done done)
{
    const Key key = keyOf(r.file, r.engineRate);
    auto& flight = inFlight_[key];
    const bool joinable = flight.job != nullptr && ! flight.job->cancel.load(std::memory_order_relaxed);
    flight.waiters.push_back({id, std::move(done), r.needContentId});
    requests_[id] = key;
    if (joinable)
        return; // joins the decode in flight (deliver() hashes afterwards if this one needs the id)
    auto it = files_.find(key);
    if (it != files_.end() && r.fresh)
        if (const auto now = FileStamp::of(r.file); now && ! now->same({it->second.modified, it->second.size}))
        {
            files_.erase(it); // whoever plays it goes on
            it = files_.end();
        }
    if (it == files_.end())
        return start(key, r, false, false);
    if (r.needContentId && it->second.info.contentId.empty())
        return start(key, r, false, true); // resident but never hashed: only the hash is missing
    // Resident: delivered from RAM on the next pump (never inside request()), through a flight without a decode.
    flight.job = std::make_shared<Job>();
    flight.job->idOnly = true;
    flight.job->fraction.store(1.0f);
    later([this, key, job = flight.job] {
        auto f = inFlight_.find(key);
        if (f == inFlight_.end() || f->second.job != job)
            return;
        auto waiters = std::move(f->second.waiters);
        inFlight_.erase(f);
        const double rate = static_cast<double>(key.second) / 1000.0;
        auto e = files_.find(key);
        if (e == files_.end()) // freed meanwhile (purge): decode again for whoever still waits
        {
            for (auto& w : waiters)
                enqueue(w.id, {fs::path(key.first), rate, w.needContentId}, std::move(w.done));
            return;
        }
        for (const auto& w : waiters)
            requests_.erase(w.id);
        LoadInfo info = e->second.info;
        info.cached = true;
        deliver(e->second.buffer, info, waiters, rate);
    });
}

void SamplePool::cancel(RequestId id)
{
    const auto r = requests_.find(id);
    if (r == requests_.end())
        return;
    const Key key = r->second;
    requests_.erase(r);
    auto f = inFlight_.find(key);
    if (f == inFlight_.end())
        return;
    auto& ws = f->second.waiters;
    const auto w = std::find_if(ws.begin(), ws.end(), [id](const Waiter& x) { return x.id == id; });
    if (w == ws.end())
        return;
    Done done = std::move(w->done);
    ws.erase(w);
    if (ws.empty() && f->second.job && ! f->second.job->reload)
        f->second.job->cancel.store(true, std::memory_order_relaxed);
    LoadInfo info;
    info.file = key.first;
    if (done)
        done(Result<SampleHandle>::failure(Decoder::kCancelled), info);
}

bool SamplePool::loadingFrom(std::string_view root) const noexcept
{
    for (const auto& [key, flight] : inFlight_)
        if (flight.job && ! flight.job->file.empty() && sampleUnderRoot(key.first, root))
            return true;
    return false;
}

float SamplePool::progress(RequestId id) const
{
    const auto r = requests_.find(id);
    if (r == requests_.end())
        return 1.0f;
    const auto f = inFlight_.find(r->second);
    if (f == inFlight_.end() || ! f->second.job)
        return 1.0f;
    return std::clamp(f->second.job->fraction.load(std::memory_order_relaxed), 0.0f, 1.0f);
}

void SamplePool::start(const Key& key, const Request& r, bool reload, bool idOnly, bool loadAnyway)
{
    auto job = std::make_shared<Job>();
    job->file = r.file;
    job->needContentId = r.needContentId;
    job->reload = reload;
    job->idOnly = idOnly;
    job->engineRate = r.engineRate;
    job->longSamples = config_.longSamples;
    job->loadAnyway = loadAnyway;
    job->inFlightTotal = inFlightBytes_;
    if (config_.keepSystemBytes > 0)
        (void) makeRoom(0);
    job->limitBytes = std::max<std::int64_t>(1, availableBytes());
    if (auto it = files_.find(key); reload && it != files_.end())
    {
        job->previousModified = it->second.modified;
        job->previousSize = it->second.size;
    }
    inFlight_[key].job = job;
    std::weak_ptr<bool> alive = alive_;
    workers_.run([job] { job->run(); },
                 [this, alive, job, key] {
                     if (! alive.expired())
                         finish(key, *job);
                 });
}

// Loads that found too many long samples open run again when others have closed: unreferenced ones go for them, and while
// a project replaces another one its tracks let go of the old samples one after another. When nothing closes any more,
// they load into memory, if they fit.
void SamplePool::retryWaiting()
{
    constexpr int kPatience = 60; // calls, one a frame: the engine lets go of a sample a little after its track
    std::vector<Key> keys;
    bool loading = false;
    for (const auto& [key, flight] : inFlight_)
        if (flight.job && flight.job->waiting)
            keys.push_back(key);
        else
            loading = true;
    if (keys.empty())
        return;
    bool closed = false;
    while (const auto* oldest = oldestUnreferenced(Which::Streamed))
        freeBuffer(oldest), closed = true;
    if (! closed && (loading || ++waitedFrames_ < kPatience))
        return;
    waitedFrames_ = 0;
    for (const auto& key : keys)
    {
        const auto job = inFlight_.at(key).job;
        if (job->cancel.load(std::memory_order_relaxed)) // nobody waits for it any more
            inFlight_.erase(key);
        else
            start(key, {job->file, job->engineRate, job->needContentId}, job->reload, false, ! closed);
    }
}

void SamplePool::finish(const Key& key, Job& job)
{
    job.releaseReserved();
    if (job.tooManyOpen)
    {
        if (const auto it = inFlight_.find(key); it != inFlight_.end() && it->second.job.get() == &job)
            job.waiting = true;
        return;
    }
    std::vector<Waiter> waiters;
    if (auto it = inFlight_.find(key); it != inFlight_.end() && it->second.job.get() == &job)
    {
        waiters = std::move(it->second.waiters);
        inFlight_.erase(it);
    }
    for (const auto& w : waiters)
        requests_.erase(w.id);
    const double rate = static_cast<double>(key.second) / 1000.0;
    if (job.displaced)
        return; // moved() has detached this job and cancelled its waiters
    if (job.unchanged) // a reload found the file as it was: whoever joined it gets the resident buffer
    {
        if (auto f = files_.find(key); f != files_.end() && ! waiters.empty())
        {
            LoadInfo info = f->second.info;
            info.cached = true;
            deliver(f->second.buffer, info, waiters, rate);
        }
        return;
    }
    if (job.error)
    {
        for (auto& w : waiters)
            if (w.done)
                w.done(*job.error, job.info);
        return;
    }
    if (job.idOnly)
    {
        auto f = files_.find(key);
        if (f == files_.end()) // freed while hashing: decode it again
        {
            for (auto& w : waiters)
                enqueue(w.id, {job.file, rate, w.needContentId}, std::move(w.done));
            return;
        }
        f->second.info.contentId = job.info.contentId;
        LoadInfo info = f->second.info;
        info.cached = true;
        deliver(f->second.buffer, info, waiters, rate);
        return;
    }

    const dsp::SampleBuffer* buffer = nullptr;
    const std::uint64_t content = job.buffer->contentId;
    if (auto same = byContent_.find(content); same != byContent_.end())
        buffer = same->second; // the same audio is already resident (another file, or an unchanged reload)
    else
    {
        const std::size_t bytes = dsp::sampleBufferBytes(job.buffer.get()) +
                                  (job.buffer->streamed() ? job.overview->bytes() : 0); // else little beside the sample
        if (! makeRoom(bytes))
        {
            const base::Error full {Decoder::kNoMemory, std::to_string(bytes) + " bytes needed"};
            for (auto& w : waiters)
                if (w.done)
                    w.done(full, job.info);
            return;
        }
        buffer = job.buffer.release();
        BufferEntry e;
        e.bytes = bytes;
        e.lastUse = ++useClock_;
        e.overview = job.overview;
        buffers_.emplace(buffer, std::move(e));
        byContent_[content] = buffer;
        resident_.fetch_add(static_cast<std::int64_t>(bytes), std::memory_order_relaxed);
    }

    const dsp::SampleBuffer* old = nullptr;
    FileEntry& f = files_[key];
    if (job.reload)
    {
        old = f.buffer;
        if (job.info.contentId.empty())
            job.info.contentId = f.info.contentId;
    }
    f.buffer = buffer;
    f.modified = job.modified;
    f.size = job.size;
    f.info = job.info;
    if (old != nullptr && old != buffer)
    {
        if (auto b = buffers_.find(old); b != buffers_.end())
            b->second.replaced = true;
        if (onReplaced)
        {
            const SampleHandle keep = SampleHandle::retain(buffer); // both stay alive across the callback
            onReplaced(old, buffer);
        }
    }
    deliver(buffer, f.info, waiters, rate);
}

void SamplePool::deliver(const dsp::SampleBuffer* buffer, const LoadInfo& info, std::vector<Waiter>& waiters,
                         double rate)
{
    if (auto b = buffers_.find(buffer); b != buffers_.end())
        b->second.lastUse = ++useClock_;
    const SampleHandle keep = SampleHandle::retain(buffer); // valid through every callback
    for (auto& w : waiters)
    {
        if (! w.done)
            continue;
        if (w.needContentId && info.contentId.empty())
        {
            enqueue(w.id, {info.file, rate, true}, std::move(w.done)); // joined a load that did not hash: hash now
            continue;
        }
        w.done(SampleHandle::retain(buffer), info);
    }
}

void SamplePool::moved(const fs::path& source, const fs::path& target)
{
    const auto oldPath = source.lexically_normal().string();
    const auto newPath = target.lexically_normal().string();
    if (oldPath == newPath)
        return;
    // A recording can immediately reuse the old name. A cached or late decode must never supply
    // the previous take under that name. Existing buffer handles stay valid.
    for (auto it = inFlight_.begin(); it != inFlight_.end();)
    {
        if (it->first.first != oldPath && it->first.first != newPath)
        {
            ++it;
            continue;
        }
        auto& flight = it->second;
        if (flight.job)
        {
            flight.job->displaced = true;
            flight.job->cancel.store(true, std::memory_order_relaxed);
        }
        for (const auto& w : flight.waiters)
            requests_.erase(w.id);
        later([file = it->first.first, waiters = std::move(flight.waiters)] {
            LoadInfo info;
            info.file = file;
            for (const auto& w : waiters)
                if (w.done)
                    w.done(Result<SampleHandle>::failure(Decoder::kCancelled), info);
        });
        it = inFlight_.erase(it);
    }
    std::erase_if(files_, [&](const auto& item) { return item.first.first == newPath; });
    for (auto it = files_.lower_bound({oldPath, 0}); it != files_.end() && it->first.first == oldPath;)
    {
        auto entry = files_.extract(it++);
        if (target.empty())
            continue;
        entry.key().first = newPath;
        entry.mapped().info.file = target;
        files_.insert(std::move(entry));
    }
}

void SamplePool::copied(const fs::path& source, const fs::path& target)
{
    const auto from = source.lexically_normal().string(), to = target.lexically_normal().string();
    if (from == to || to.empty())
        return;
    const auto stamp = FileStamp::of(target);
    for (auto it = files_.lower_bound({from, 0}); it != files_.end() && it->first.first == from; ++it)
    {
        auto entry = it->second;
        entry.info.file = target;
        if (stamp)
            entry.modified = stamp->modified, entry.size = stamp->size;
        files_.insert_or_assign({to, it->first.second}, std::move(entry));
    }
}

void SamplePool::reloadIfChanged(const fs::path& file)
{
    const std::string path = file.lexically_normal().string();
    std::vector<Key> keys;
    for (const auto& [key, e] : files_)
        if (key.first == path && inFlight_.count(key) == 0)
            keys.push_back(key);
    for (const auto& key : keys)
    {
        const auto& e = files_.at(key);
        start(key, {e.info.file, static_cast<double>(key.second) / 1000.0, ! e.info.contentId.empty()}, true, false);
    }
}

void SamplePool::reloadAllIfChanged()
{
    std::vector<fs::path> files;
    for (const auto& [key, e] : files_)
        if (files.empty() || files.back() != fs::path(key.first))
            files.emplace_back(key.first);
    for (const auto& f : files)
        reloadIfChanged(f);
}

const Overview& SamplePool::overview(const dsp::SampleBuffer* h) const
{
    static const Overview empty;
    const auto it = buffers_.find(h);
    return it != buffers_.end() && it->second.overview ? *it->second.overview : empty;
}

const Overview* SamplePool::channelOverview(const dsp::SampleBuffer* h, int channel)
{
    const auto it = buffers_.find(h);
    if (it == buffers_.end() || h == nullptr || h->channels < 2 || channel < 0 || channel > 1)
        return nullptr;
    auto& entry = it->second;
    if (entry.channels)
        return &(*entry.channels)[static_cast<std::size_t>(channel)];
    if (entry.channelsBuilding)
        return nullptr;
    entry.channelsBuilding = true;
    struct Build
    {
        SampleHandle held;
        std::array<Overview, 2> result;
    };
    auto build = std::make_shared<Build>();
    build->held = SampleHandle::retain(h);
    std::weak_ptr<bool> alive = alive_;
    workers_.run(
        [build] {
            build->result[0] = Overview::build(*build->held.get(), 0);
            build->result[1] = Overview::build(*build->held.get(), 1);
        },
        [this, alive, build, h] {
            if (! alive.expired())
                if (const auto e = buffers_.find(h); e != buffers_.end())
                {
                    e->second.channels = std::make_shared<const std::array<Overview, 2>>(std::move(build->result));
                    e->second.channelsBuilding = false;
                    if (h->streamed())
                    {
                        const auto bytes = (*e->second.channels)[0].bytes() + (*e->second.channels)[1].bytes();
                        e->second.bytes += bytes;
                        resident_.fetch_add(static_cast<std::int64_t>(bytes), std::memory_order_relaxed);
                    }
                }
            build->held.reset(); // the buffer's reference goes on the message thread
        });
    return nullptr;
}

const dsp::SampleBuffer* SamplePool::find(const fs::path& file, double engineRate) const
{
    const auto it = files_.find(keyOf(file, engineRate));
    return it != files_.end() ? it->second.buffer : nullptr;
}

std::optional<FileStamp> FileStamp::of(const fs::path& file)
{
    std::error_code ec;
    FileStamp out {fs::last_write_time(file, ec), 0};
    if (! ec)
        out.size = static_cast<std::int64_t>(fs::file_size(file, ec));
    return ec ? std::nullopt : std::optional(out);
}

bool FileStamp::same(const FileStamp& other) const noexcept
{
    constexpr auto kFatStep = std::chrono::seconds(2);
    const auto apart = modified > other.modified ? modified - other.modified : other.modified - modified;
    return size == other.size && apart <= kFatStep;
}

std::optional<FileStamp> SamplePool::stamp(const fs::path& file, double engineRate, const dsp::SampleBuffer* buffer) const
{
    const auto it = files_.find(keyOf(file, engineRate));
    if (it == files_.end() || it->second.buffer != buffer)
        return std::nullopt;
    return FileStamp {it->second.modified, it->second.size};
}

SidecarTempo SamplePool::tempo(const fs::path& file, double engineRate) const
{
    const auto it = files_.find(keyOf(file, engineRate));
    if (it == files_.end())
        return {};
    const auto& info = it->second.info;
    return {info.sidecarBpm, info.sidecarBars};
}

bool SamplePool::uses(const fs::path& file) const
{
    const std::string path = file.lexically_normal().string();
    for (const auto& [key, e] : files_)
        if (key.first == path && e.buffer->refs.load(std::memory_order_acquire) > 0)
            return true;
    return false;
}

std::int64_t SamplePool::cachedBytes() const
{
    std::int64_t total = 0;
    for (const auto& [h, e] : buffers_)
        if (h->refs.load(std::memory_order_acquire) == 0)
            total += static_cast<std::int64_t>(e.bytes);
    return total;
}

void SamplePool::freeBuffer(const dsp::SampleBuffer* h)
{
    const auto it = buffers_.find(h);
    if (it == buffers_.end())
        return;
    resident_.fetch_sub(static_cast<std::int64_t>(it->second.bytes), std::memory_order_relaxed);
    buffers_.erase(it);
    if (auto c = byContent_.find(h->contentId); c != byContent_.end() && c->second == h)
        byContent_.erase(c);
    for (auto f = files_.begin(); f != files_.end();)
        f = f->second.buffer == h ? files_.erase(f) : std::next(f);
    dsp::freeSampleBuffer(h);
}

const dsp::SampleBuffer* SamplePool::oldestUnreferenced(Which which) const
{
    const dsp::SampleBuffer* oldest = nullptr;
    std::uint64_t when = ~std::uint64_t {0};
    for (const auto& [h, e] : buffers_)
        if (h->refs.load(std::memory_order_acquire) == 0 && e.lastUse < when && (which == Which::Any || h->streamed()))
            oldest = h, when = e.lastUse;
    return oldest;
}

bool SamplePool::makeRoom(std::size_t bytes)
{
    while (residentBytes() + static_cast<std::int64_t>(bytes) > config_.limitBytes)
    {
        const dsp::SampleBuffer* oldest = oldestUnreferenced();
        if (oldest == nullptr)
            return false;
        freeBuffer(oldest);
    }
    if (config_.keepSystemBytes > 0)
    {
        for (;;)
        {
            const auto osAvail = base::os::availableMemory();
            if (osAvail == 0 ||
                static_cast<std::int64_t>(osAvail) >= config_.keepSystemBytes + static_cast<std::int64_t>(bytes))
                break;
            const dsp::SampleBuffer* oldest = oldestUnreferenced();
            if (oldest == nullptr)
                return false;
            freeBuffer(oldest);
        }
    }
    return true;
}

std::size_t SamplePool::collect()
{
    retryWaiting();
    const std::uint64_t zero = dsp::zeroReleaseCount();
    if (zero == lastZeroCount_)
        return 0;
    lastZeroCount_ = zero;
    std::size_t freed = 0;
    std::vector<const dsp::SampleBuffer*> replaced;
    std::int64_t cached = 0, open = 0;
    const auto length = [](const dsp::SampleBuffer* h) {
        return h->streamed() ? static_cast<std::int64_t>(h->stream->size()) : 0;
    };
    for (const auto& [h, e] : buffers_)
        if (h->refs.load(std::memory_order_acquire) == 0)
        {
            if (e.replaced)
                replaced.push_back(h);
            else
                cached += static_cast<std::int64_t>(e.bytes), open += length(h);
        }
    for (const auto* h : replaced)
        freeBuffer(h), ++freed;
    while (open > config_.cacheOpenBytes)
    {
        const dsp::SampleBuffer* oldest = oldestUnreferenced(Which::Streamed);
        if (oldest == nullptr)
            break;
        open -= length(oldest);
        cached -= static_cast<std::int64_t>(buffers_.at(oldest).bytes);
        freeBuffer(oldest), ++freed;
    }
    while (cached > config_.cacheBytes)
    {
        const dsp::SampleBuffer* oldest = oldestUnreferenced();
        if (oldest == nullptr)
            break;
        cached -= static_cast<std::int64_t>(buffers_.at(oldest).bytes);
        freeBuffer(oldest), ++freed;
    }
    return freed;
}

std::size_t SamplePool::purge()
{
    std::size_t freed = 0;
    while (const dsp::SampleBuffer* h = oldestUnreferenced())
        freeBuffer(h), ++freed;
    lastZeroCount_ = dsp::zeroReleaseCount();
    return freed;
}
} // namespace services::library
