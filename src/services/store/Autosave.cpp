#include "services/store/Autosave.h"

#include "base/Log.h"
#include "base/os/File.h"
#include "base/os/Thread.h"
#include "base/threads/Spawn.h"
#include "model/Project.h"
#include "services/store/AtomicWriter.h"
#include "services/store/Bundle.h"
#include "services/store/Cbor.h"
#include "services/store/Pace.h"

#include <atomic>
#include <system_error>
#include <utility>

namespace services::store
{
namespace fs = std::filesystem;
using base::Result;

struct Autosave::Job
{
    explicit Job(Pace::Rate rate) noexcept : pace(rate) {}

    std::shared_ptr<const model::Project> snapshot;
    fs::path file;
    SaveOptions options;
    std::function<Result<void>()> record; // Config::recordUntitled, for a project without a file
    edit::DirtyChunks taken;
    bool full = false;
    bool source = false;        // of an import never saved: its source files go along
    bool sourceLeftOut = false; // … but there was no room for them
    Result<void> result;
    Pace pace;
    std::atomic<bool> done {false};
    base::os::Thread thread;

    void run()
    {
        bool installed = false;
        result = saveBundle(*snapshot, file, options, &installed);
        if (! result && ! installed && source) // the edits alone: they are nowhere else
        {
            options.copyAssetsFrom = fs::path {};
            result = saveBundle(*snapshot, file, options);
            sourceLeftOut = result.ok();
        }
        if (result && record)
            result = record();
        done.store(true, std::memory_order_release);
    }
    void runInBackground()
    {
        const Pace::Scope paced(pace);
        run();
    }
    void join() // whoever waits does not wait for the rests
    {
        pace.hurry();
        thread.join();
    }
};

Autosave::Autosave(edit::CommandBus& bus, Config config) : bus_(bus), config_(std::move(config)), snapshot_(bus)
{
    changes_ = bus_.subscribe(
        [this](const edit::ChangeSet& c)
        {
            if (c.touches(edit::Structure::Project))
                full_ = true;
            pending_.merge(c.dirty());
        });
}

Autosave::~Autosave()
{
    if (job_)
        job_->join();
}

fs::path Autosave::fileFor(const fs::path& folder, const std::string& name, bool untitled)
{
    std::string safe;
    for (const char c : name)
        safe += c == '/' || c == '\\' || c == ':' || static_cast<unsigned char>(c) < 0x20 ? '_' : c;
    if (safe.empty() || safe == "." || safe == "..")
        safe = "untitled";
    return (untitled ? folder / "untitled" : folder) / (safe + ".sixteen");
}

std::uint32_t Autosave::stampOf(const fs::path& bundle)
{
    if (bundle.empty())
        return 0;
    auto bytes = base::os::readFile((bundle / "manifest.cbor").string(), 1 << 20);
    return bytes ? crc32c(bytes.value()) : 0;
}

std::optional<Autosave::Header> Autosave::readHeader(const fs::path& copy)
{
    auto bytes = base::os::readFile((copy / kHeaderFile).string(), 64 * 1024);
    if (! bytes)
        return std::nullopt;
    auto v = cbor::decode(bytes.value());
    if (! v || ! v.value().isMap())
        return std::nullopt;
    const auto& m = v.value();
    const auto* format = m.find(1);
    if (format == nullptr || ! format->isText() || format->asText() != "freesp16-autosave")
        return std::nullopt;
    Header h;
    if (const auto* n = m.find(2); n != nullptr && n->isText())
        h.name = n->asText();
    if (const auto* p = m.find(3); p != nullptr && p->isText())
        h.project = fs::path(p->asText());
    if (const auto* b = m.find(4); b != nullptr && b->isInt())
        h.base = static_cast<std::uint32_t>(b->asInt());
    if (const auto* bits = m.find(5); bits != nullptr && bits->isInt() && bits->asInt() > 0)
        h.protection.damagedChunks = static_cast<unsigned long long>(bits->asInt());
    if (const auto* ro = m.find(6))
        h.protection.readOnly = ro->asBool();
    if (const auto* t = m.find(7); t != nullptr && t->isText() && fs::path(t->asText()).filename() == t->asText())
        h.title = t->asText();
    return h;
}

std::optional<fs::path> Autosave::newerThan(const fs::path& folder, const std::string& name, const fs::path& bundle,
                                            const fs::path& before, const fs::path& saved)
{
    const auto copy = fileFor(folder, name, bundle.empty());
    const auto header = readHeader(copy);
    if (! header || (header->project != bundle && (before.empty() || header->project != before)) ||
        header->base != stampOf(saved.empty() ? bundle : saved))
        return std::nullopt;
    std::error_code ec;
    if (! fs::is_regular_file(copy / "manifest.cbor", ec))
        return std::nullopt;
    return copy;
}

void Autosave::setTarget(std::string name, fs::path bundle)
{
    waitForWrite();
    name_ = name.empty() ? std::string("untitled") : std::move(name);
    bundle_ = std::move(bundle);
    base_ = stampOf(bundle_);
    importTitle_.clear();
    importFolder_.clear();
    protection_ = {};
    pending_ = {};
    pendingSinceMs_.reset();
    full_ = true;
}

void Autosave::setImport(std::string title, fs::path folder)
{
    importTitle_ = std::move(title);
    importFolder_ = std::move(folder);
}

bool Autosave::unsaved() const noexcept { return bus_.dirty() && pending_.any(); }

void Autosave::tick(double nowMs, bool playing)
{
    if (job_ && job_->done.load(std::memory_order_acquire))
        finish();
    if (job_)
        return;
    if (! bus_.dirty())
    {
        // Undone back to the saved state: the copy holds nothing worth restoring.
        if (pending_.any())
        {
            discardCopy();
            pending_ = {};
        }
        pendingSinceMs_.reset();
        stopCopying();
        return;
    }
    if (! pending_.any())
        return;
    if (! pendingSinceMs_)
        pendingSinceMs_ = nowMs;
    const double interval = playing ? std::max(config_.playingIntervalMs, config_.idleIntervalMs)
                                    : config_.idleIntervalMs;
    if (! enabled_)
        return stopCopying();
    copying_ = copying_ || nowMs - *pendingSinceMs_ >= interval;
    if (copying_ && snapshot_.step())
        writeNow();
}

void Autosave::stopCopying() noexcept
{
    if (std::exchange(copying_, false))
        snapshot_.release();
}

bool Autosave::standAside()
{
    stopCopying();
    if (job_ && job_->done.load(std::memory_order_acquire))
        finish();
    return job_ == nullptr;
}

std::shared_ptr<Autosave::Job> Autosave::prepare()
{
    auto job = std::make_shared<Job>(config_.pace);
    job->snapshot = snapshot_.take(); // what tick() has not copied yet is copied here
    copying_ = false;
    job->file = file();
    job->full = full_;
    if (bundle_.empty())
        job->record = config_.recordUntitled;
    job->taken = pending_;
    job->options.dirty = full_ ? Dirty::all() : Dirty {pending_.project, pending_.scenes};
    if (! recordingsFrom_.empty())
        job->options.recordingsFrom = {recordingsFrom_};
    job->source = ! importFolder_.empty();
    if (full_) // this project's source files, if any, and not those of the project the last copy was of
        job->options.copyAssetsFrom = importFolder_;
    cbor::Value header(cbor::Map {});
    header.set(1, cbor::Value(std::string("freesp16-autosave")));
    header.set(2, cbor::Value(name_));
    header.set(3, cbor::Value(bundle_.string()));
    header.set(4, cbor::Value(static_cast<std::int64_t>(base_)));
    if (protection_.damagedChunks.any())
        header.set(5, protection_.damagedChunks.to_ullong());
    if (protection_.readOnly)
        header.set(6, true);
    if (! importTitle_.empty())
        header.set(7, cbor::Value(importTitle_));
    job->options.extraFiles.push_back({kHeaderFile, cbor::encode(header)});
    pending_ = {};
    full_ = false;
    pendingSinceMs_.reset();
    return job;
}

bool Autosave::writeNow()
{
    if (job_ || ! unsaved())
        return false;
    std::error_code ec;
    fs::create_directories(config_.folder, ec);
    auto job = prepare();
    auto body = [raw = job.get()] { raw->runInBackground(); };
    auto started = config_.threads != nullptr
                       ? base::threads::spawn(*config_.threads, base::threads::Role::Worker, body, "autosave")
                       : base::os::Thread::start({.name = "autosave"}, body);
    if (! started)
    {
        job->run(); // no thread: write here
        job_ = std::move(job);
        finish();
        return true;
    }
    job->thread = std::move(started.value());
    job_ = std::move(job);
    APP_LOG_DEBUG("autosave", "writing %s", job_->file.string().c_str());
    return true;
}

Result<void> Autosave::writeBlocking()
{
    waitForWrite();
    if (! unsaved())
        return {};
    std::error_code ec;
    fs::create_directories(config_.folder, ec);
    job_ = prepare();
    job_->run();
    auto result = job_->result;
    finish();
    return result;
}

void Autosave::finish()
{
    auto job = std::move(job_);
    if (! job)
        return;
    job->join();
    if (! job->result || job->sourceLeftOut)
    {
        // Nothing lost: those chunks are still to write, and the copy may be torn or lack files — write it whole next
        // time.
        pending_.merge(job->taken);
        full_ = true;
    }
    if (job->result)
    {
        ++writes_;
        APP_LOG_DEBUG("autosave", "%s: %u rests, longest piece of work %u us", job->file.string().c_str(),
                      static_cast<unsigned>(job->pace.rests()), static_cast<unsigned>(job->pace.longestUs()));
    }
    else
        APP_LOG_WARN("autosave", "%s: %s", job->file.string().c_str(), job->result.error().message.c_str());
    if (job->sourceLeftOut)
        APP_LOG_WARN("autosave", "%s: written without the import's source files", job->file.string().c_str());
    if (onWritten)
        onWritten(job->result);
}

void Autosave::waitForWrite()
{
    stopCopying();
    if (job_)
    {
        job_->join();
        finish();
    }
}

void Autosave::hurry(bool on) noexcept
{
    if (job_)
        job_->pace.hurry(on);
}

void Autosave::refreshBase(const fs::path& saved)
{
    if (const auto stamp = stampOf(saved); stamp != 0)
        base_ = stamp;
}

void Autosave::onSaved(const edit::DirtyChunks& since, std::uint32_t stamp)
{
    waitForWrite();
    discardCopy();
    if (stamp != 0)
        base_ = stamp;
    else
        refreshBase(bundle_);
    pending_ = since;
    pendingSinceMs_.reset();
}

void Autosave::discardCopy()
{
    std::error_code ec;
    for (const auto& copy : {AtomicWriter::restOf(file()), file()}) // B.rest alone would be put back at the next start
        fs::remove_all(copy, ec);
    full_ = true;
}
} // namespace services::store
