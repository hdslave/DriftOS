// The boot film's file (made by tools/gen/gen_film.py): a header, then every picture as MPEG-1 video for VideoDecoder.
// Two streams: the film, and from the picture where Home first shows, a view for each (gui/film/Mixer.h says what is in
// one). Little-endian:
//
//   "DRIFTFLM", u32 version (1), u16 width, height, pictures a second, pictures, still, first view, u32 0
//   pictures × u32 size, then (pictures − first view) × {u32 size, u32 reach in 1/256 pixel}; the film's data, the
//   views'
//
// `still`: the first pictures are static, and may be shown again and again before the film goes on.
#pragma once

#include "base/Result.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace gui::film
{
class Film
{
public:
    static base::Result<Film> open(const std::string& path);

    int width() const noexcept { return width_; }
    int height() const noexcept { return height_; }
    int rate() const noexcept { return rate_; }
    int pictures() const noexcept { return static_cast<int>(pictures_.size()); }
    int still() const noexcept { return still_; }
    // The first picture with a view; pictures() when there is none.
    int firstView() const noexcept { return firstView_; }
    float reach(int picture) const noexcept { return views_[static_cast<std::size_t>(picture - firstView_)].reach; }

    // Single-reader file access before preload.
    bool readPicture(int picture, std::vector<std::uint8_t>& to);
    bool readView(int picture, std::vector<std::uint8_t>& to);

    // On a worker before playback. A successful read closes the file and both decoders can use these spans at once.
    bool preload(const std::atomic<bool>& stop);
    std::span<const std::uint8_t> pictureData(int picture) const noexcept;
    std::span<const std::uint8_t> viewData(int picture) const noexcept;

private:
    struct Part
    {
        std::uint32_t offset = 0, size = 0;
        float reach = 0;
    };
    struct Close
    {
        void operator()(std::FILE* f) const noexcept { std::fclose(f); }
    };
    bool read(const Part& part, std::vector<std::uint8_t>& to);

    std::unique_ptr<std::FILE, Close> file_;
    std::unique_ptr<std::uint8_t[]> data_;
    int width_ = 0, height_ = 0, rate_ = 0, still_ = 0, firstView_ = 0;
    std::vector<Part> pictures_, views_;
};
} // namespace gui::film
