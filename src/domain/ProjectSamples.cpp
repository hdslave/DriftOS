#include "domain/ProjectSamples.h"

#include "base/Log.h"
#include "base/Sha256.h"
#include "base/os/Fat.h"
#include "base/os/File.h"
#include "domain/Render.h"
#include "dsp/SampleBuffer.h"
#include "services/decks/SongReader.h"
#include "services/interop/sp16/StockDisk.h"
#include "services/library/AudioFile.h"
#include "services/store/Pace.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <system_error>
#include <utility>

namespace domain::projectSamples
{
namespace fs = std::filesystem;
namespace lib = services::library;
namespace sp = services::interop::sp16;
using services::store::Pace;

namespace
{
constexpr std::size_t kPiece = 64 * 1024;
constexpr std::uint64_t kSpare = 8u << 20;       // what the rest of the save may need
constexpr std::uint64_t kCluster = 32u << 10;    // of a FAT disk: a file has whole ones
constexpr std::size_t kMostTempo = 64 * 1024;    // a tempo file is far smaller
constexpr std::size_t kLongestName = 64;         // as lib::safeFileName
constexpr int kMostNames = 1000;                 // "<name> 1000"

bool isPlainFile(const fs::path& p)
{
    std::error_code ec;
    return fs::is_regular_file(fs::symlink_status(p, ec));
}

// The file that a sample becomes, piece by piece.
class Audio
{
public:
    virtual ~Audio() = default;
    virtual std::uint64_t size() const = 0;
    // The bytes from `at`, a piece at most; `at` is where the last piece ended, or 0. Empty: they cannot be read.
    virtual std::span<const std::byte> piece(std::uint64_t at) = 0;
};

class FileAudio final : public Audio
{
public:
    // `hashed`: contentId() will be asked for.
    FileAudio(base::os::InputFile file, bool hashed) : file_(std::move(file)), bytes_(kPiece), hashes_(hashed) {}
    std::uint64_t size() const override { return static_cast<std::uint64_t>(file_.size()); }
    std::span<const std::byte> piece(std::uint64_t at) override
    {
        const auto want = static_cast<std::size_t>(std::min<std::uint64_t>(kPiece, size() - at));
        if (file_.read(static_cast<std::int64_t>(at), bytes_.data(), want) != want)
            return {};
        file_.dropCache(static_cast<std::int64_t>(at), static_cast<std::int64_t>(want));
        const std::span<const std::byte> bytes(bytes_.data(), want);
        if (at == 0)
        {
            hash_.reset();
            hashed_ = 0;
        }
        if (hashes_ && at == hashed_)
        {
            hash_.update(bytes);
            hashed_ += want;
        }
        return bytes;
    }
    // Of what was read, once that was all of it.
    std::string contentId() { return hashed_ == size() ? "sha256:" + base::Sha256::hex(hash_.finish()) : std::string {}; }

private:
    base::os::InputFile file_;
    std::vector<std::byte> bytes_;
    bool hashes_;
    base::Sha256 hash_;
    std::uint64_t hashed_ = 0;
};

// The file has the content that a sample's id names, as far as an id can tell. All of the file is read; for a song's id
// (services/decks/SongReader.h) only pieces of it.
bool hasContent(const fs::path& file, const std::string& id, const std::atomic<bool>* stop)
{
    if (id.starts_with("song:"))
    {
        const auto source = lib::FileSource::open(file);
        const auto there = source ? services::decks::songIdOf(*source.value()) : base::Result<std::string>(source.error());
        return there && there.value() == id;
    }
    const auto expected = lib::contentOf(id);
    if (expected.empty())
        return true;
    auto opened = base::os::InputFile::open(file.string());
    if (! opened)
        return false;
    FileAudio audio(std::move(opened).value(), true);
    for (std::uint64_t at = 0; at < audio.size();)
    {
        const auto bytes = audio.piece(at).size();
        if (bytes == 0 || (stop != nullptr && stop->load(std::memory_order_relaxed)))
            return false;
        at += bytes;
        Pace::point(bytes);
    }
    return audio.contentId() == expected;
}

// A loaded sample as a WAV file of the depth it is held in.
class LoadedAudio final : public Audio
{
public:
    explicit LoadedAudio(lib::SampleHandle sample) : sample_(std::move(sample))
    {
        depth_ = depthOf(*sample_.get());
        channels_ = channelsOf(*sample_.get());
        header_ = render::wavHeader(static_cast<std::size_t>(sample_->frames), static_cast<unsigned>(channels_),
                                    sample_->sampleRate, depth_);
    }
    static bool fits(const dsp::SampleBuffer& b) // in the 32 bits a WAV file has for its size
    {
        constexpr std::int64_t kMostFrame = 8, kHeaders = 1024;
        return b.frames > 0 && b.frames <= (std::int64_t {UINT32_MAX} - kHeaders) / kMostFrame;
    }
    static std::uint64_t bytesOf(const dsp::SampleBuffer& b) // without the header
    {
        return static_cast<std::uint64_t>(b.frames) * static_cast<std::uint64_t>(channelsOf(b) * depthOf(b) / 8);
    }
    std::uint64_t size() const override { return header_.size() + bytesOf(*sample_.get()); }
    std::span<const std::byte> piece(std::uint64_t at) override
    {
        if (at < header_.size())
            return header_;
        const auto start = static_cast<std::int64_t>((at - header_.size()) / static_cast<std::uint64_t>(frameBytes()));
        const auto count = static_cast<int>(std::min<std::int64_t>(kFrames, sample_->frames - start));
        const auto n = static_cast<std::size_t>(count);
        bytes_.resize(n * static_cast<std::size_t>(frameBytes()));
        values_.resize(n);
        for (int c = 0; c < channels_; ++c)
        {
            dsp::readFrames(*sample_.get(), c, start, count, values_.data());
            for (std::size_t i = 0; i < n; ++i)
                put(bytes_.data() + (i * static_cast<std::size_t>(channels_) + static_cast<std::size_t>(c)) *
                                        static_cast<std::size_t>(depth_ / 8),
                    values_[i]);
        }
        if (sample_->streamed() && sample_->stream->failed())
            return {};
        return bytes_;
    }

private:
    static constexpr std::int64_t kFrames = 8192;
    static int depthOf(const dsp::SampleBuffer& b)
    {
        const auto format = dsp::valueFormat(b.format);
        return format == dsp::SampleFormat::Int16 ? 16 : format == dsp::SampleFormat::Int24 ? 24 : 32;
    }
    static int channelsOf(const dsp::SampleBuffer& b) { return b.channels == 1 ? 1 : 2; }
    int frameBytes() const { return channels_ * depth_ / 8; }
    void put(std::byte* to, float v) const
    {
        std::uint32_t bits = 0;
        if (depth_ == 32)
            std::memcpy(&bits, &v, sizeof bits);
        else // a value of this depth, which the float holds exactly
            bits = static_cast<std::uint32_t>(std::lround(static_cast<double>(v) * (depth_ == 24 ? 8388608.0 : 32768.0)));
        for (int i = 0; i < depth_ / 8; ++i)
            to[i] = static_cast<std::byte>(bits >> (8 * i) & 0xFFu);
    }

    lib::SampleHandle sample_;
    int depth_ = 16, channels_ = 1;
    std::vector<std::byte> header_, bytes_;
    std::vector<float> values_;
};

std::vector<std::byte> tempoFile(const Loaded& sample)
{
    if (sample.tempo.bpm <= 0.0 && sample.tempo.bars <= 0.0)
        return {};
    return sp::encodeWavDat({sample.tempo.bars, sample.tempo.bpm, sample.buffer->frames});
}

struct Item // to copy
{
    std::string id, path, name; // of its SampleRef, but `name` is never empty
    fs::path file;              // {}: from memory
    const Loaded* loaded = nullptr;
    bool verify = false;
};

enum class Written
{
    Yes,
    No,    // this one cannot be copied
    NoRoom // nor can any other
};

bool isFull(const base::Error& e) { return e.code == ENOSPC || e.code == EDQUOT; }

class Copier
{
public:
    Copier(fs::path staging, const fs::path& kept, const std::atomic<bool>* stop)
        : folder_(std::move(staging) / lib::kBundleSamplesFolder), stop_(stop)
    {
        list(folder_);
        if (! kept.empty())
            list(kept_ = kept / lib::kBundleSamplesFolder);
    }

    // Under the name `file` has, or the next free one. `name`: the one it got.
    Written add(Audio& audio, std::span<const std::byte> tempo, const std::string& file, std::string& name)
    {
        before_ = written_.size();
        for (int n = 1; n <= kMostNames; ++n)
        {
            name = numbered(file, n);
            if (! taken(name))
                return write(audio, tempo, name);
            if (const auto there = existing(name); ! there.empty())
                if (auto real = spelled(there); ! real.empty() && same(audio, tempo, there))
                {
                    name = std::move(real);
                    return Written::Yes;
                }
            if (stopped())
                break;
        }
        return Written::No;
    }
    bool stopped() const { return stop_ != nullptr && stop_->load(std::memory_order_relaxed); }

    void takeBack() // what the last add() wrote; not a copy that it found there
    {
        std::error_code ec;
        for (; written_.size() > before_; written_.pop_back())
        {
            names_.erase(lower(written_.back().filename().string()));
            fs::remove(written_.back(), ec);
        }
    }

    void undo() // the disk is full: what is there of the copies goes
    {
        std::error_code ec;
        for (const auto& file : written_)
            fs::remove(file, ec);
        if (made_)
            fs::remove(folder_, ec);
    }

private:
    static std::string lower(std::string s)
    {
        std::transform(s.begin(), s.end(), s.begin(),
                       [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
        return s;
    }
    void list(const fs::path& folder)
    {
        std::error_code ec;
        for (fs::directory_iterator it(folder, ec), end; ! ec && it != end; it.increment(ec))
            names_.insert(lower(it->path().filename().string()));
    }
    static std::string numbered(const std::string& file, int n)
    {
        if (n == 1)
            return file;
        const fs::path path(file);
        const auto end = " " + std::to_string(n) + path.extension().string();
        auto stem = path.stem().string();
        if (stem.size() + end.size() > kLongestName)
        {
            auto keep = kLongestName - end.size();
            while (keep > 0 && (static_cast<unsigned char>(stem[keep]) & 0xC0) == 0x80) // a UTF-8 sequence stays whole
                --keep;
            stem.resize(keep);
        }
        return stem + end;
    }
    // The tempo file's name too: one that lies there alone would become this sample's.
    bool taken(const std::string& name) const
    {
        const auto there = [this](const std::string& n) {
            std::error_code ec; // the disk knows which other letters are the same to it
            return names_.contains(lower(n)) || fs::exists(fs::symlink_status(folder_ / n, ec)) ||
                   (! kept_.empty() && fs::exists(fs::symlink_status(kept_ / n, ec)));
        };
        return there(name) || there(name + ".dat");
    }
    fs::path existing(const std::string& name) const
    {
        for (const auto& folder : {folder_, kept_})
            if (! folder.empty() && isPlainFile(folder / name))
                return folder / name;
        return {};
    }
    // Its name as its folder has it. FAT finds it by other letters too, and a disk that the project goes to may not. "": by
    // its short name, which is another one in another folder.
    static std::string spelled(const fs::path& file)
    {
        const auto name = file.filename().string();
        std::string other;
        std::error_code ec;
        for (fs::directory_iterator it(file.parent_path(), ec), end; ! ec && it != end; it.increment(ec))
        {
            const auto there = it->path().filename().string();
            if (there == name)
                return name;
            if (lower(there) == lower(name))
                other = there;
        }
        return other;
    }
    bool same(Audio& audio, std::span<const std::byte> tempo, const fs::path& file) const
    {
        auto other = base::os::InputFile::open(file.string());
        if (! other || static_cast<std::uint64_t>(other->size()) != audio.size())
            return false;
        const fs::path beside = file.string() + ".dat";
        std::vector<std::byte> tempoThere;
        if (isPlainFile(beside))
        {
            auto read = base::os::readFile(beside.string(), kMostTempo);
            if (! read)
                return false;
            tempoThere = std::move(read).value();
        }
        if (! std::equal(tempo.begin(), tempo.end(), tempoThere.begin(), tempoThere.end()))
            return false;
        std::vector<std::byte> there(kPiece);
        for (std::uint64_t at = 0; at < audio.size();)
        {
            const auto bytes = audio.piece(at);
            if (bytes.empty() || stopped())
                return false;
            there.resize(bytes.size());
            if (other->read(static_cast<std::int64_t>(at), there.data(), there.size()) != there.size() ||
                std::memcmp(there.data(), bytes.data(), there.size()) != 0)
                return false;
            other->dropCache(static_cast<std::int64_t>(at), static_cast<std::int64_t>(there.size()));
            at += bytes.size();
            Pace::point(2 * bytes.size());
        }
        return true;
    }
    // FAT gives each long name a short one too ("KICKDR~1.WAV") that is free in its folder. A file of the project that is
    // really called so has to be in the new folder first, or it could not go there.
    Written takeShortNames()
    {
        std::error_code ec;
        std::vector<fs::path> files;
        if (! kept_.empty() && kept_ != folder_)
            for (fs::directory_iterator it(kept_, ec), end; ! ec && it != end; it.increment(ec))
                if (lib::isShortName(it->path().filename().string()) && isPlainFile(it->path()))
                    files.push_back(it->path());
        for (const auto& file : files)
            if (const auto to = folder_ / file.filename(); ! fs::exists(fs::symlink_status(to, ec)))
            {
                auto r = base::os::copyFile(file.string(), to.string(), []() noexcept { Pace::point(64 * 1024); });
                if (r)
                    r = base::os::syncTable(folder_.parent_path().string());
                if (r)
                    r = base::os::syncFile(to.string());
                if (! r)
                {
                    APP_LOG_WARN("samples", "%s: %s", file.c_str(), r.error().detail.c_str());
                    fs::remove(to, ec);
                    return isFull(r.error()) ? Written::NoRoom : Written::No;
                }
                written_.push_back(to);
                ++before_; // not the add()'s in hand
            }
        return Written::Yes;
    }

    Written write(Audio& audio, std::span<const std::byte> tempo, const std::string& name)
    {
        std::error_code ec;
        made_ = fs::create_directories(folder_, ec) || made_;
        if (! shortNamesTaken_)
            if (const auto taken = takeShortNames(); taken != Written::Yes)
                return taken;
        shortNamesTaken_ = true;
        const auto file = folder_ / name;
        const auto failed = [&](const base::Error& e) {
            APP_LOG_WARN("samples", "%s is not copied into the project: %s", name.c_str(),
                         (e.detail.empty() ? e.message : e.detail).c_str());
            fs::remove(file, ec);
            fs::remove(file.string() + ".dat", ec);
            return isFull(e) ? Written::NoRoom : Written::No;
        };
        auto out = base::os::OutputFile::create(file.string());
        if (! out)
            return failed(out.error());
        for (std::uint64_t at = 0; at < audio.size();)
        {
            if (stopped())
                return failed({"The save was cut short"});
            const auto bytes = audio.piece(at);
            if (bytes.empty())
                return failed({"The sample cannot be read"});
            const auto end = static_cast<std::int64_t>(at + bytes.size());
            if (auto r = out->write(static_cast<std::int64_t>(at), bytes); ! r)
                return failed(r.error());
            if (auto r = out->writeAlong(end); ! r)
                return failed(r.error());
            at += bytes.size();
            Pace::point(2 * bytes.size());
        }
        std::optional<base::os::OutputFile> dat;
        if (! tempo.empty())
        {
            auto made = base::os::OutputFile::create(file.string() + ".dat");
            if (! made)
                return failed(made.error());
            dat = std::move(made.value());
            if (auto r = dat->write(0, tempo); ! r)
                return failed(r.error());
        }
        // The copies can take longer than the kernel lets a new folder's name wait, so a cut may find this one by it.
        if (auto r = base::os::syncTable(folder_.parent_path().string()); ! r)
            return failed(r.error());
        if (auto r = out->sync(); ! r)
            return failed(r.error());
        out->dropCache();
        if (dat)
            if (auto r = dat->sync(); ! r)
                return failed(r.error());
        Pace::rest();
        names_.insert(lower(name));
        written_.push_back(file);
        if (! tempo.empty())
        {
            names_.insert(lower(name) + ".dat");
            written_.emplace_back(file.string() + ".dat");
        }
        return Written::Yes;
    }

    fs::path folder_, kept_;
    const std::atomic<bool>* stop_;
    std::set<std::string> names_; // of both folders, in small letters: FAT does not tell them apart
    std::vector<fs::path> written_;
    std::size_t before_ = 0; // of them, those that earlier add()s wrote
    bool made_ = false;
    bool shortNamesTaken_ = false;
};

// From its file, when that is the project's recording.
Written copyFromFile(const Item& item, Copier& copier, std::string& name, const std::atomic<bool>* stop)
{
    const auto expected = lib::contentOf(item.id);
    const auto loadedFrom = item.loaded != nullptr ? item.loaded->file : std::nullopt;
    const auto now = lib::FileStamp::of(item.file);
    const bool asLoaded = loadedFrom && now && loadedFrom->same(*now);
    if (expected.empty() && loadedFrom && ! asLoaded)
        return Written::No;
    if (item.verify && item.loaded == nullptr && ! hasContent(item.file, item.id, stop)) // else each save would copy it first
        return Written::No;
    auto file = base::os::InputFile::open(item.file.string());
    if (! file)
        return Written::No;
    std::vector<std::byte> tempo;
    if (const auto beside = sp::sampleSidecar(item.file); ! beside.empty())
    {
        auto read = base::os::readFile(beside.string(), kMostTempo);
        if (! read)
            return Written::No;
        tempo = std::move(read).value();
    }
    FileAudio audio(std::move(file).value(), ! expected.empty() && ! asLoaded && (item.loaded != nullptr || item.verify));
    const auto written = copier.add(audio, tempo, lib::safeFileName(item.file.filename().string()), name);
    if (written != Written::Yes || expected.empty() || asLoaded || audio.contentId() == expected)
        return written;
    if (item.loaded == nullptr && ! item.verify)
        return written; // nothing says that it is not the player's own new version
    copier.takeBack();
    return Written::No;
}

Written copyFromMemory(const Item& item, Copier& copier, std::string& name)
{
    if (item.loaded == nullptr || ! LoadedAudio::fits(*item.loaded->buffer.get()))
        return Written::No;
    LoadedAudio audio(item.loaded->buffer);
    const auto from = item.file.empty() ? fs::path(lib::splitLocation(item.path).path) : item.file;
    return copier.add(audio, tempoFile(*item.loaded), lib::safeFileName(from.stem().string() + ".wav"), name);
}

void addOnce(std::vector<std::string>& names, const std::string& name)
{
    if (std::find(names.begin(), names.end(), name) == names.end())
        names.push_back(name);
}

struct Found
{
    std::vector<Item> items; // to copy
    std::vector<std::string> missing;
    std::uint64_t bytes = 0; // of the items
};

// `bundles`: where a sample that is in the project already may be ({}: none).
Found find(const std::vector<model::SampleRef>& refs, const std::set<std::string>& ids,
           const Sources& sources, const std::array<fs::path, 2>& bundles)
{
    Found out;
    const auto inProject = [&](const std::string& relative) {
        const auto file = fs::path(lib::kBundleSamplesFolder) / relative;
        return lib::safeRelativePath(relative) && std::any_of(bundles.begin(), bundles.end(), [&](const auto& bundle) {
            return ! bundle.empty() && isPlainFile(bundle / file);
        });
    };
    std::set<std::string> seen;
    for (const auto& ref : refs)
    {
        if (! ids.contains(ref.id) || ! seen.insert(ref.id).second)
            continue;
        Item item {ref.id, ref.path, ref.name.empty() ? ref.path : ref.name, {}};
        item.verify = sources.verify.contains(ref.id);
        if (const auto place = lib::splitLocation(ref.path); place.kind == lib::LocationKind::Bundle)
        {
            if (inProject(place.path))
                continue;
        }
        else if (const auto file = lib::resolveLocation(place, sources.roots))
        {
            std::error_code ec;
            if (fs::is_regular_file(*file, ec))
                item.file = *file;
        }
        if (const auto it = sources.loaded.find(ref.id); it != sources.loaded.end() && it->second.buffer)
            item.loaded = &it->second;
        if (item.file.empty() && item.loaded == nullptr)
        {
            addOnce(out.missing, item.name);
            continue;
        }
        std::error_code ec;
        const std::uint64_t size = item.file.empty() ? LoadedAudio::bytesOf(*item.loaded->buffer.get())
                                                     : fs::file_size(item.file, ec);
        out.bytes += ec ? 0 : (size / kCluster + 1) * kCluster;
        out.items.push_back(std::move(item));
    }
    return out;
}
} // namespace

std::set<std::string> played(const model::Project& project)
{
    std::set<std::string> ids;
    for (const auto& scene : project.scenes)
        for (const auto& track : scene.tracks)
            if (track.type == model::TrackType::Sample && ! track.playback.sample.empty())
                ids.insert(track.playback.sample);
            else if (track.type == model::TrackType::Deck && ! track.deck.song.empty())
                ids.insert(track.deck.song);
    return ids;
}

std::vector<std::string> notFound(const model::Project& project, const Sources& sources, const fs::path& bundle)
{
    return notFound(project.samples, played(project), sources, bundle);
}

std::vector<std::string> notFound(const std::vector<model::SampleRef>& refs, const std::set<std::string>& ids,
                                  const Sources& sources, const fs::path& bundle)
{
    return find(refs, ids, sources, {bundle}).missing;
}

namespace
{
Collected copy(const model::Project& project, const Sources& sources, const fs::path& staging, const fs::path& kept,
               const std::atomic<bool>* stop)
{
    Collected out;
    auto [items, missing, needed] = find(project.samples, played(project), sources, {staging, kept});
    out.missing = std::move(missing);
    if (items.empty())
        return out;

    const auto full = [&] {
        out.noRoom = static_cast<int>(items.size());
        out.paths.clear();
        return out;
    };
    if (const auto room = base::os::freeBytes(staging.string()); room && room.value() < needed + kSpare)
        return full();
    Copier copier(staging, kept, stop);
    for (const auto& item : items)
    {
        if (copier.stopped())
            break;
        std::string name;
        auto written = item.file.empty() ? Written::No : copyFromFile(item, copier, name, stop);
        if (written == Written::No)
            written = copyFromMemory(item, copier, name);
        if (written == Written::NoRoom)
        {
            copier.undo();
            return full();
        }
        if (written == Written::Yes)
            out.paths[{item.id, item.path}] = std::string(lib::kBundlePrefix) + "/" + name;
        else if (! copier.stopped())
            addOnce(out.missing, item.name);
    }
    if (out.paths.empty())
        return out;
    out.samples = project.samples;
    for (auto& ref : out.samples)
        if (const auto it = out.paths.find({ref.id, ref.path}); it != out.paths.end())
        {
            ref.path = it->second;
            ref.elsewhere = false;
        }
    return out;
}
} // namespace

Collected collect(const model::Project& project, const Sources& sources, const fs::path& staging, const fs::path& kept,
                  const std::atomic<bool>* stop)
{
    auto out = sources.copy ? copy(project, sources, staging, kept, stop) : Collected {};
    const auto marks = [&](const model::SampleRef& ref) {
        return ! ref.elsewhere && ! ref.path.starts_with(lib::kBundlePrefix) && sources.elsewhere.contains(ref.id);
    };
    const auto& now = out.samples.empty() ? project.samples : out.samples;
    if (std::none_of(now.begin(), now.end(), marks))
        return out;
    if (out.samples.empty())
        out.samples = project.samples;
    for (auto& ref : out.samples)
        ref.elsewhere = ref.elsewhere || marks(ref);
    return out;
}
} // namespace domain::projectSamples
