// Plays the boot film (gui/film/Film.h) once, while the program behind it goes on starting. Two worker threads work
// ahead of the clock, one on the pictures and one on how Home is seen through them. Whenever the second would wait, it
// helps the first to turn its picture into pixels, so both cores share the work from the first picture on. The UI
// thread asks once a frame what to show and never waits for them.
//
// The film shows the user's own Home through its splash: the UI thread draws Home into memory and hands it over
// (setHome) well before that, as wantsHome() asks.
//
// If the film cannot be buffered or played, Home is there. Once buffered it needs no more reads from the stick.
#pragma once

#include "base/os/Thread.h"
#include "base/threads/ThreadMap.h"
#include "gui/film/Film.h"
#include "gui/film/Mixer.h"
#include "gui/film/VideoDecoder.h"
#include "gui/render/DrawList.h"

#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace gui::film
{
// Which picture's time it is. The screen is asked at its own refresh, and few make 60 in a second: the SP-16's makes
// 59.5. By the time alone, a picture would then be seen for one refresh or for three every second or so, not for two.
// So the film goes with a screen that is this near; on the SP-16 it lasts a hundredth longer.
class PictureClock
{
public:
    void start(double nowMs, double pictureMs) noexcept
    {
        // The pictures' times lie a quarter of one before the ticks, so that a tick a little early still finds its own.
        pictureMs_ = pictureMs;
        startedMs_ = nowMs - pictureMs / 4;
    }
    bool started() const noexcept { return pictureMs_ > 0; }
    int due(double nowMs) const noexcept { return started() ? static_cast<int>((nowMs - startedMs_) / pictureMs_) : 0; }
    // A new picture was shown at this tick.
    void shown(double nowMs) noexcept
    {
        const double since = (nowMs - startedMs_) / pictureMs_ - 0.25;
        const double lateMs = (since - std::round(since)) * pictureMs_;
        if (std::abs(lateMs) <= kNearMs)
            startedMs_ += lateMs / 4; // softly: a tick is never quite on time
    }
    // Leaves so much time out: the pictures come that much later.
    void hold(double ms) noexcept { startedMs_ += ms; }

private:
    static constexpr double kNearMs = 3;
    double startedMs_ = 0, pictureMs_ = 0;
};

class Player
{
public:
    struct Options
    {
        bool sixteenBit = false; // the screen has 16 bits a pixel (Mixer)
        // So many repeats of the still pictures before the film goes on: a launcher that fades over from static of its
        // own needs static under it until it is gone. Rounded so that no picture follows itself.
        int stillRepeats = 0;
    };

    // Starts reading at once, so that the first pictures are there when the screen is.
    Player(std::string path, const base::threads::ThreadMap& map, Options options);
    ~Player(); // ends the film and waits for the threads
    Player(const Player&) = delete;
    Player& operator=(const Player&) = delete;

    enum class Show : std::uint8_t
    {
        Nothing, // the first picture is on its way: leave the screen as it is
        Same,    // the picture of the frame before
        Next,    // image() is a new one
        Over     // from now on always: draw Home
    };
    // Once a frame of the screen. The film's clock starts with the first picture shown.
    Show frame(double nowMs);
    // Called once after presenting the first frame to a launcher. Renderer setup is outside the fade.
    void firstPresented(double nowMs) noexcept;
    const Image& image() const noexcept { return image_; }
    // Its number, the repeats counted in; −1 before the first.
    int onScreen() const noexcept { return front_ == nullptr ? -1 : front_->number; }

    // Home is wanted (again): it may still change what the splash shows, or the splash still waits for the first one.
    bool wantsHome() const noexcept;
    // width × height pixels, 0xXXRRGGBB. They are taken over, and `pixels` is left with room for the next ones.
    void setHome(std::vector<std::uint32_t>& pixels);

    // Ends the film: the next frame() says Over. From any thread.
    void stop() noexcept;
    // The film is over and its threads have ended: deleting this waits for nothing.
    bool atRest() const noexcept { return running_.load(std::memory_order_acquire) == 0; }

    static constexpr int kWidth = 800, kHeight = 480; // the only size played: the unit's canvas
    static constexpr double kFirstWaitMs = 250;       // how long the first picture may take
    static constexpr double kStallMs = 500;           // how far the film may fall behind
    static constexpr double kPauseMs = 100;           // a frame that comes this late was a pause of the program
    static constexpr double kMostPausedMs = 2000;     // and the film waits for so much of those

private:
    // The splash is the most work: these are made before it, so that it may take longer than it lasts.
    static constexpr std::size_t kAhead = 12;      // pictures ready before their time
    static constexpr std::size_t kViewsAhead = 10; // views of Home ready before their pictures
    static constexpr int kBand = 48;               // so many rows a thread mixes at a time

    struct Frame
    {
        std::vector<std::uint32_t> pixels;
        int number = -1; // in what is shown: the repeats, then the film
    };
    struct View
    {
        SeenHome home;
        bool leftOut = false; // too late to be made
    };

    // The picture that is being turned into pixels.
    struct Mixing
    {
        const Planes* picture = nullptr;
        const SeenHome* home = nullptr;
        Frame* frame = nullptr;
        bool mirrored = false;
        int next = kHeight; // the first row nobody has taken yet
        int busy = 0;       // bands being worked on
    };

    void run(void (Player::*body)());
    void playPictures();
    void playViews();
    void mixBands(Mixer& mixer, std::unique_lock<std::mutex>& lock);
    template <typename Ready> bool mixUntil(Mixer& mixer, std::unique_lock<std::mutex>& lock, Ready ready);
    bool takeHome(const HomeView& view, Mixer& mixer);
    void fail(const char* what);
    void waitOutPause(double nowMs);
    int shown() const noexcept { return repeats_ + film_->pictures(); }
    // The first view of Home is made from here on. Earlier, Home may still change.
    bool homeIsDue() const noexcept;

    std::string path_;
    const bool sixteenBit_;
    std::optional<Film> film_; // one compressed copy for both workers
    int repeats_ = 0;

    std::mutex mutex_;
    // Room for a frame or a view, a view that is ready, a picture to mix or its last band, Home, its time, or the end.
    std::condition_variable work_;
    bool buffered_ = false;
    std::array<Frame, kAhead + 2> frames_;
    std::array<View, kViewsAhead> views_; // in order, so none needs a number
    std::deque<Frame*> freeFrames_, readyFrames_;
    std::deque<View*> freeViews_, readyViews_;
    Mixing mixing_;
    std::vector<std::uint32_t> homeNext_;
    bool homeIsNew_ = false;

    std::vector<std::uint32_t> home_; // the views' thread's own copy
    std::atomic<bool> stop_{false};
    std::atomic<int> running_{0};
    std::atomic<int> due_{0}; // the frame whose time it is

    // UI thread
    Frame* front_ = nullptr;
    Image image_;
    int seen_ = 0, filmSeen_ = 0;
    int missed_ = 0;
    double lastShownMs_ = 0, longestGapMs_ = 0;
    bool homeGiven_ = false;
    std::optional<double> firstAskedMs_;
    double askedMs_ = 0, pausedMs_ = 0;
    PictureClock clock_;

    std::array<base::os::Thread, 2> threads_; // last: they use everything above
};
} // namespace gui::film
