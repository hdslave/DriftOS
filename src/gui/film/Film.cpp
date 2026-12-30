#include "gui/film/Film.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <new>

namespace gui::film
{
namespace
{
constexpr std::size_t kHeader = 28;
constexpr std::uint32_t kLargest = 1u << 20; // no picture of a sound film is larger

std::uint32_t number(const std::uint8_t* at, int bytes) noexcept
{
    std::uint32_t v = 0;
    for (int i = bytes; i-- > 0;)
        v = v << 8 | at[i];
    return v;
}
} // namespace

base::Result<Film> Film::open(const std::string& path)
{
    const auto refuse = [&path](const char* why)
    { return base::Error{"The boot film cannot be played", path + ": " + why}; };
    Film film;
    film.file_.reset(std::fopen(path.c_str(), "rb"));
    if (! film.file_)
        return refuse(std::strerror(errno));
    std::array<std::uint8_t, kHeader> head{};
    if (std::fread(head.data(), 1, head.size(), film.file_.get()) != head.size() ||
        std::memcmp(head.data(), "DRIFTFLM", 8) != 0 || number(head.data() + 8, 4) != 1)
        return refuse("not a film of this version");
    const auto field = [&head](std::size_t i) { return static_cast<int>(number(head.data() + 12 + 2 * i, 2)); };
    film.width_ = field(0);
    film.height_ = field(1);
    film.rate_ = field(2);
    const int pictures = field(3);
    film.still_ = field(4);
    film.firstView_ = field(5);
    constexpr int kSide = 16; // of a macroblock
    if (film.width_ < kSide || film.width_ > 1920 || film.width_ % kSide != 0 || film.height_ < kSide ||
        film.height_ > 1088 || film.height_ % kSide != 0 || film.rate_ < 1 || film.rate_ > 60 || pictures < 1 ||
        pictures > 60 * film.rate_ || film.still_ < 1 || film.still_ > film.firstView_ || film.still_ > 12 ||
        film.firstView_ > pictures)
        return refuse("its header makes no sense");
    const auto count = static_cast<std::size_t>(pictures), views = static_cast<std::size_t>(pictures - film.firstView_);
    std::vector<std::uint8_t> table(count * 4 + views * 8);
    if (! table.empty() && std::fread(table.data(), 1, table.size(), film.file_.get()) != table.size())
        return refuse("cut short");
    film.pictures_.resize(count);
    film.views_.resize(views);
    std::uint32_t offset = static_cast<std::uint32_t>(kHeader + table.size());
    const auto* at = table.data();
    for (auto* parts : {&film.pictures_, &film.views_})
        for (auto& part : *parts)
        {
            part.offset = offset;
            part.size = number(at, 4);
            at += 4;
            if (part.size == 0 || part.size > kLargest)
                return refuse("its table makes no sense");
            offset += part.size;
            if (parts == &film.views_)
            {
                part.reach = static_cast<float>(number(at, 4)) / 256.0f;
                at += 4;
                if (part.reach > 1920.0f)
                    return refuse("its table makes no sense");
            }
            if (offset > 1u << 28)
                return refuse("too long");
        }
    return film;
}

bool Film::read(const Part& part, std::vector<std::uint8_t>& to)
{
    if (! file_)
        return false;
    to.resize(part.size);
    return std::fseek(file_.get(), static_cast<long>(part.offset), SEEK_SET) == 0 &&
           std::fread(to.data(), 1, to.size(), file_.get()) == to.size();
}

bool Film::preload(const std::atomic<bool>& stop)
{
    // The table was validated at open. Read exactly what it names, even if the file has trailing data.
    constexpr std::size_t kLimit = 12 * 1024 * 1024;
    constexpr std::size_t kChunk = 128 * 1024;
    const auto& last = views_.empty() ? pictures_.back() : views_.back();
    const auto start = pictures_.front().offset;
    const std::size_t size = last.offset + last.size - start;
    if (! file_ || size > kLimit || stop.load() || std::fseek(file_.get(), static_cast<long>(start), SEEK_SET) != 0)
        return false;
    std::unique_ptr<std::uint8_t[]> data(new (std::nothrow) std::uint8_t[size]);
    if (! data)
        return false;
    for (std::size_t pos = 0; pos < size; pos += kChunk)
    {
        const auto n = std::min(kChunk, size - pos);
        if (stop.load() || std::fread(data.get() + pos, 1, n, file_.get()) != n)
            return false;
    }
    file_.reset();
    data_ = std::move(data);
    return true;
}

std::span<const std::uint8_t> Film::pictureData(int picture) const noexcept
{
    const auto& part = pictures_[static_cast<std::size_t>(picture)];
    return {data_.get() + (part.offset - pictures_.front().offset), part.size};
}

std::span<const std::uint8_t> Film::viewData(int picture) const noexcept
{
    const auto& part = views_[static_cast<std::size_t>(picture - firstView_)];
    return {data_.get() + (part.offset - pictures_.front().offset), part.size};
}

bool Film::readPicture(int picture, std::vector<std::uint8_t>& to)
{
    return read(pictures_[static_cast<std::size_t>(picture)], to);
}

bool Film::readView(int picture, std::vector<std::uint8_t>& to)
{
    return read(views_[static_cast<std::size_t>(picture - firstView_)], to);
}
} // namespace gui::film
