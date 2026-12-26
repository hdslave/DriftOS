// SONG DATA (gui/screens/utility/SongDataView.h) over the deck host: the list is read and deleted on a worker.
#include "app/DeckHost.h"
#include "app/UiRouter.h"
#include "app/views/system/SystemViews.h"

#include "gui/screens/utility/SongDataView.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace app
{
namespace
{
class SongDataPart final : public std::enable_shared_from_this<SongDataPart>
{
public:
    using View = gui::screens::SongDataView;
    explicit SongDataPart(AppContext& c) : ctx_(c) {}

    const View& view() const noexcept { return view_; }

    bool read()
    {
        if (ctx_.decks == nullptr)
            return false;
        const auto ticket = ++ticket_;
        view_.ready = false;
        ++view_.changes;
        ctx_.decks->listSongs([self = weak_from_this(), ticket](std::vector<DeckHost::KnownSong> songs) {
            if (const auto part = self.lock(); part != nullptr && part->ticket_ == ticket)
                part->take(std::move(songs));
        });
        return true;
    }
    bool mark(int row, bool on)
    {
        if (row < 0 || row >= static_cast<int>(view_.songs.size()))
            return false;
        view_.songs[static_cast<std::size_t>(row)].marked = on;
        ++view_.changes;
        return true;
    }
    bool markAll(int which)
    {
        for (auto& s : view_.songs)
            s.marked = which == View::All || (which == View::NotFound && ! s.found);
        ++view_.changes;
        return true;
    }
    bool deleteMarked()
    {
        if (ctx_.decks == nullptr || ! view_.ready)
            return false;
        std::vector<std::string> gone;
        for (std::size_t i = 0; i < view_.songs.size(); ++i)
            if (view_.songs[i].marked)
                gone.push_back(ids_[i]);
        if (gone.empty())
            return false;
        ++ticket_;
        view_.ready = false;
        ++view_.changes;
        ctx_.decks->forgetSongs(std::move(gone), [self = weak_from_this()] {
            if (const auto part = self.lock())
                part->read();
        });
        return true;
    }

private:
    void take(std::vector<DeckHost::KnownSong> songs)
    {
        view_.songs.clear();
        ids_.clear();
        for (auto& s : songs)
        {
            const auto& d = s.kept.data;
            View::Song row;
            row.name = d.name.empty() ? s.kept.song : d.name;
            row.seconds = d.sampleRate > 0 ? static_cast<double>(d.frames) / d.sampleRate : 0.0;
            row.bpm = d.grid.known() && d.sampleRate > 0 ? 60.0 * d.sampleRate / d.grid.beat : 0.0;
            row.hotCues = static_cast<int>(std::ranges::count_if(d.hotCues, [](std::int64_t c) { return c >= 0; }));
            row.bytes = s.kept.bytes;
            row.found = s.found;
            row.loaded = s.loaded;
            view_.songs.push_back(std::move(row));
            ids_.push_back(std::move(s.kept.song));
        }
        view_.ready = true;
        ++view_.changes;
    }

    AppContext& ctx_;
    View view_;
    std::vector<std::string> ids_; // of view_.songs
    std::uint64_t ticket_ = 0;     // of the latest read
};
} // namespace

void registerSongData(UiRouter& router, AppContext& context)
{
    namespace screens = gui::screens;
    auto part = std::make_shared<SongDataPart>(context);
    router.addView(screens::kSongDataView, [part] { return static_cast<const void*>(&part->view()); });
    router.addCommand(screens::kSongDataRead, [part](const gui::UiCommand&) { return part->read(); });
    router.addCommand(screens::kSongDataMark, [part](const gui::UiCommand& c) { return part->mark(c.a, c.b != 0); });
    router.addCommand(screens::kSongDataMarkAll, [part](const gui::UiCommand& c) { return part->markAll(c.a); });
    router.addCommand(screens::kSongDataDelete, [part](const gui::UiCommand&) { return part->deleteMarked(); });
}
} // namespace app
