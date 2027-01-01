#include "services/decks/SongStore.h"

#include "services/decks/SongReader.h"
#include "services/store/AtomicWriter.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>

namespace services::decks
{
namespace fs = std::filesystem;

namespace
{
constexpr std::string_view kFirstLine = "driftos-song 1"; // another analysis is another number
constexpr std::string_view kAnyVersion = "driftos-song ";
constexpr std::string_view kWave = "DWV1";
constexpr std::size_t kMostText = 64 * 1024;

std::string slurp(const fs::path& file, std::size_t most)
{
    std::ifstream in(file, std::ios::binary);
    std::string text;
    if (in)
    {
        text.resize(most + 1);
        in.read(text.data(), static_cast<std::streamsize>(text.size()));
        text.resize(static_cast<std::size_t>(in.gcount()));
    }
    return text.size() > most ? std::string() : text;
}

std::string oneLine(std::string_view text)
{
    std::string out(text);
    std::replace_if(out.begin(), out.end(), [](char c) { return c == '\n' || c == '\r'; }, ' ');
    return out;
}

// Up to N numbers, separated by blanks. False: not all there, or something else.
template <typename T, std::size_t N>
bool numbers(std::string_view text, std::array<T, N>& out)
{
    const char *at = text.data(), *end = text.data() + text.size();
    for (auto& v : out)
    {
        while (at < end && *at == ' ')
            ++at;
        const auto r = std::from_chars(at, end, v);
        if (r.ec != std::errc {})
            return false;
        at = r.ptr;
    }
    return at == end;
}
} // namespace

bool SongData::hasCues() const noexcept
{
    return cue != 0 || std::ranges::any_of(hotCues, [](std::int64_t c) { return c != kNoCue; });
}

fs::path SongStore::file(std::string_view song, std::string_view extension) const
{
    constexpr std::string_view kSong = "song:";
    if (! song.starts_with(kSong) || folder_.empty())
        return {};
    song.remove_prefix(kSong.size());
    const auto hex = [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); };
    if (song.empty() || song.size() > 64 || ! std::ranges::all_of(song, hex))
        return {};
    return folder_ / (std::string(song) + std::string(extension));
}

std::optional<SongData> SongStore::read(std::string_view song) const
{
    const auto path = file(song, ".song");
    if (path.empty())
        return std::nullopt;
    const auto text = slurp(path, kMostText);
    std::string_view rest = text;
    const auto line = [&rest] {
        const auto end = std::min(rest.find('\n'), rest.size());
        const auto out = rest.substr(0, end);
        rest.remove_prefix(std::min(rest.size(), end + 1));
        return out;
    };
    const auto first = line();
    if (! first.starts_with(kAnyVersion))
        return std::nullopt;
    SongData d;
    while (! rest.empty())
    {
        const auto all = line();
        const auto key = all.substr(0, all.find(' '));
        const auto value = all.substr(std::min(all.size(), key.size() + 1));
        std::array<std::int64_t, 1> one {};
        std::array<std::int64_t, 2> two {};
        std::array<double, 1> real {};
        std::array<double, 2> reals {};
        if (key == "name")
            d.name = value;
        else if (key == "path")
            d.path = value;
        else if (key == "frames" && numbers(value, one))
            d.frames = one[0];
        else if (key == "rate" && numbers(value, real))
            d.sampleRate = real[0];
        else if (key == "analysed" && numbers(value, one))
            d.analysed = one[0] != 0;
        else if (key == "beats" && numbers(value, reals))
            d.grid = {reals[0], reals[1]};
        else if (key == "column" && numbers(value, one))
            d.framesPerColumn = one[0];
        else if (key == "beat-one" && numbers(value, one))
            d.beatOne = one[0];
        else if (key == "cue" && numbers(value, one))
            d.cue = one[0];
        else if (key == "hotcue" && numbers(value, two) && two[0] >= 0 && two[0] < base::kPads)
            d.hotCues[static_cast<std::size_t>(two[0])] = two[1];
    }
    const auto inSong = [&d](std::int64_t frame) { return frame >= 0 && frame <= d.frames; };
    if (d.frames <= 0 || ! std::isfinite(d.sampleRate) || d.sampleRate <= 0 || d.sampleRate > SongReader::kMaxRate)
        return std::nullopt;
    if (d.beatOne < 0 || d.beatOne >= d.frames)
        d.beatOne = -1;
    if (! inSong(d.cue))
        d.cue = 0;
    for (auto& c : d.hotCues)
        if (! inSong(c))
            c = SongData::kNoCue;
    const bool beats = std::isfinite(d.grid.beat) && std::isfinite(d.grid.downbeat) &&
                       (d.grid.beat == 0 || (d.grid.beat > 0.1 * d.sampleRate && d.grid.beat < 4.0 * d.sampleRate)) &&
                       std::fabs(d.grid.downbeat) <= static_cast<double>(d.frames);
    if (first != kFirstLine || ! beats || d.framesPerColumn <= 0)
    {
        d.analysed = false; // to be found again; the cues stay
        d.grid = {};
    }
    return d;
}

bool SongStore::readWave(std::string_view song, dsp::SongPeaks& peaks) const
{
    const auto path = file(song, ".wave");
    if (path.empty())
        return false;
    const auto size = kWave.size() + static_cast<std::size_t>(3 * peaks.count());
    const auto bytes = slurp(path, size);
    if (bytes.size() != size || ! bytes.starts_with(kWave))
        return false;
    const auto at = [&bytes](std::size_t i) { return static_cast<std::uint8_t>(bytes[i]); };
    for (std::int64_t c = 0; c < peaks.count(); ++c)
    {
        const auto i = kWave.size() + static_cast<std::size_t>(3 * c);
        peaks.set(c, {at(i), at(i + 1), at(i + 2)});
    }
    return true;
}

base::Result<void> SongStore::write(std::string_view song, const SongData& given, const dsp::SongPeaks* peaks,
                                    std::uint64_t turn)
{
    const auto path = file(song, ".song"), wave = file(song, ".wave");
    if (path.empty())
        return {};
    std::lock_guard lock(mutex_);
    auto& last = written_[path.stem().string()];
    if (turn < last)
        return {};
    last = turn;
    std::error_code ec;
    fs::create_directories(folder_, ec);
    if (! std::exchange(tidied_, true))
        try
        {
            store::AtomicWriter::recoverLeftovers(folder_);
        }
        catch (const fs::filesystem_error&) // a stick pulled in the middle of it: the write below says so
        {
        }
    const auto now = read(song);
    auto data = given;
    if (! data.analysed && now && now->analysed && now->frames == data.frames)
    {
        data.analysed = true;
        data.grid = now->grid;
        data.framesPerColumn = now->framesPerColumn;
        peaks = nullptr;
    }
    const auto size = kWave.size() + static_cast<std::size_t>(peaks != nullptr ? 3 * peaks->count() : 0);
    const bool same = now && now->analysed && now->framesPerColumn == data.framesPerColumn &&
                      fs::file_size(wave, ec) == size && ! ec;
    if (data.analysed && peaks != nullptr && ! same) // before the text that says it is there
    {
        std::string bytes(kWave);
        bytes.reserve(size);
        for (std::int64_t c = 0; c < peaks->count(); ++c)
        {
            const auto word = peaks->columns()[c].load(std::memory_order_relaxed);
            for (const int shift : {0, 8, 16})
                bytes.push_back(static_cast<char>(word >> shift & 0xffu));
        }
        if (auto r = store::AtomicWriter::writeFileAtomically(wave, bytes); ! r)
            return r;
    }
    char numbers[256];
    std::snprintf(numbers, sizeof numbers,
                  "frames %lld\nrate %.17g\nanalysed %d\nbeats %.17g %.17g\ncolumn %lld\ncue %lld\n",
                  static_cast<long long>(data.frames), data.sampleRate, data.analysed ? 1 : 0, data.grid.beat,
                  data.grid.downbeat, static_cast<long long>(data.framesPerColumn), static_cast<long long>(data.cue));
    std::string text = std::string(kFirstLine) + "\nname " + oneLine(data.name) + "\npath " + oneLine(data.path) +
                       "\n" + numbers;
    if (data.beatOne >= 0)
        text += "beat-one " + std::to_string(data.beatOne) + "\n";
    for (std::size_t i = 0; i < data.hotCues.size(); ++i)
        if (data.hotCues[i] != SongData::kNoCue)
            text += "hotcue " + std::to_string(i) + " " + std::to_string(data.hotCues[i]) + "\n";
    return store::AtomicWriter::writeFileAtomically(path, std::string_view(text));
}

std::vector<SongStore::Entry> SongStore::list() const
{
    std::vector<Entry> out;
    std::error_code ec;
    if (folder_.empty())
        return out;
    for (auto it = fs::directory_iterator(folder_, ec); ! ec && it != fs::directory_iterator(); it.increment(ec))
    {
        if (it->path().extension() != ".song")
            continue;
        Entry e;
        e.song = "song:" + it->path().stem().string();
        auto data = read(e.song);
        if (! data)
            continue;
        e.data = std::move(*data);
        for (const auto* extension : {".song", ".wave"})
        {
            std::error_code none;
            if (const auto n = fs::file_size(file(e.song, extension), none); ! none)
                e.bytes += n;
        }
        out.push_back(std::move(e));
    }
    std::ranges::sort(out, [](const Entry& a, const Entry& b) {
        return a.data.name != b.data.name ? a.data.name < b.data.name : a.song < b.song;
    });
    return out;
}

void SongStore::remove(std::string_view song)
{
    const auto now = turn(); // a write that is still on its way is not to bring it back
    std::lock_guard lock(mutex_);
    std::error_code ec;
    if (const auto path = file(song, ".song"); ! path.empty())
        written_[path.stem().string()] = now;
    for (const auto* extension : {".song", ".wave"})
        if (const auto path = file(song, extension); ! path.empty())
            fs::remove(path, ec);
}
} // namespace services::decks
