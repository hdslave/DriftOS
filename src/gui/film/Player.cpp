#include "gui/film/Player.h"

#include "base/Log.h"
#include "base/os/Time.h"
#include "base/threads/Spawn.h"

#include <algorithm>
#include <utility>

namespace gui::film
{
Player::Player(std::string path, const base::threads::ThreadMap& map, Options options)
    : path_(std::move(path)), sixteenBit_(options.sixteenBit)
{
    auto film = Film::open(path_);
    if (! film)
    {
        fail(film.error().detail.c_str());
        return;
    }
    film_ = std::move(film.value());
    if (film_->width() != kWidth || film_->height() != kHeight)
    {
        fail("another size than the screen's");
        return;
    }
    // The still pictures as they are, then mirrored: a round of two never shows the same one twice in a row, and ends
    // so that the film's own first picture is not the one just seen.
    const int round = film_->still() * 2;
    repeats_ = std::max(options.stillRepeats, 0) / round * round;
    for (auto& f : frames_)
        freeFrames_.push_back(&f);
    for (auto& v : views_)
        freeViews_.push_back(&v);

    struct Job
    {
        void (Player::*body)();
        const char* name;
    };
    constexpr std::array<Job, 2> kJobs{{{&Player::playPictures, "film"}, {&Player::playViews, "film-view"}}};
    for (std::size_t i = 0; i < kJobs.size(); ++i)
    {
        running_.fetch_add(1, std::memory_order_acq_rel);
        auto thread = base::threads::spawn(
            map, base::threads::Role::Worker, [this, body = kJobs[i].body] { run(body); }, kJobs[i].name);
        if (! thread)
        {
            running_.fetch_sub(1, std::memory_order_acq_rel);
            fail(thread.error().detail.c_str());
            return;
        }
        threads_[i] = std::move(thread.value());
    }
}

Player::~Player()
{
    stop();
    for (auto& t : threads_)
        if (t.joinable())
            t.join();
}

void Player::stop() noexcept
{
    {
        const std::lock_guard lock(mutex_);
        stop_.store(true, std::memory_order_release);
    }
    work_.notify_all();
}

void Player::fail(const char* what)
{
    APP_LOG_WARN("film", "%s: %s", path_.c_str(), what);
    stop();
}

void Player::run(void (Player::*body)())
{
    (this->*body)();
    running_.fetch_sub(1, std::memory_order_acq_rel);
}

// --- the UI thread ---

void Player::firstPresented(double nowMs) noexcept
{
    if (onScreen() == 0 && nowMs > askedMs_)
    {
        clock_.hold(nowMs - askedMs_);
        lastShownMs_ = askedMs_ = nowMs;
    }
}

// The program still has much to do while the film plays: right after the first picture it attaches the MIDI ports and
// the audio interfaces, and no frame comes until that is done. The film goes on from where it was instead of leaving
// out what would have been seen in that time. Only the repeats of its static go by, for the launcher's lasts no longer.
void Player::waitOutPause(double nowMs)
{
    const double since = nowMs - askedMs_;
    const int before = clock_.due(askedMs_);
    askedMs_ = nowMs;
    if (! clock_.started() || since < kPauseMs)
        return;
    const int due = clock_.due(nowMs);
    const int next = std::max(before + 1, std::min(due, repeats_));
    const double ms = std::min((due - next) * 1000.0 / film_->rate(), kMostPausedMs - pausedMs_);
    if (ms <= 0)
        return;
    pausedMs_ += ms;
    clock_.hold(ms);
}

Player::Show Player::frame(double nowMs)
{
    if (stop_.load(std::memory_order_acquire))
        return Show::Over;
    if (! firstAskedMs_)
        firstAskedMs_ = nowMs;
    waitOutPause(nowMs);
    const double pictureMs = 1000.0 / film_->rate();
    const int due = clock_.due(nowMs);
    if (due >= shown())
    {
        APP_LOG_INFO("film", "over: %d of %d pictures shown, %.0f ms of pauses, film %d of %d, %d late ticks, "
                             "longest film gap %.0f ms",
                     seen_, shown(), pausedMs_, filmSeen_, film_->pictures(), missed_, longestGapMs_);
        stop();
        return Show::Over;
    }
    due_.store(due, std::memory_order_relaxed);
    Frame* next = nullptr;
    {
        const std::lock_guard lock(mutex_);
        while (! readyFrames_.empty() && readyFrames_.front()->number <= due)
        {
            if (next != nullptr)
                freeFrames_.push_back(next); // its time went by unseen
            next = readyFrames_.front();
            readyFrames_.pop_front();
        }
        if (next != nullptr && front_ != nullptr)
            freeFrames_.push_back(front_);
    }
    if (next == nullptr)
    {
        if (front_ != nullptr && due > front_->number)
            ++missed_;
        const bool late =
            front_ == nullptr ? nowMs - *firstAskedMs_ > kFirstWaitMs : (due - front_->number) * pictureMs > kStallMs;
        if (late)
        {
            if (front_ != nullptr)
                APP_LOG_WARN("film", "due %d, on screen %d, %.0f ms since last picture, %d late ticks", due,
                             front_->number, nowMs - lastShownMs_, missed_);
            fail(front_ == nullptr ? "not ready in time" : "too slow");
            return Show::Over;
        }
        return front_ == nullptr ? Show::Nothing : Show::Same;
    }
    work_.notify_all();
    front_ = next;
    if (clock_.started())
    {
        if (filmSeen_ > 0)
            longestGapMs_ = std::max(longestGapMs_, nowMs - lastShownMs_);
        clock_.shown(nowMs);
    }
    else
        clock_.start(nowMs, pictureMs);
    lastShownMs_ = nowMs;
    image_.pixels = front_->pixels.data();
    image_.width = image_.stride = static_cast<std::uint16_t>(kWidth);
    image_.height = static_cast<std::uint16_t>(kHeight);
    ++image_.serial;
    ++seen_;
    if (front_->number >= repeats_)
        ++filmSeen_;
    return Show::Next;
}

bool Player::wantsHome() const noexcept
{
    return film_ && ! stop_.load(std::memory_order_acquire) && (! homeGiven_ || ! homeIsDue());
}

bool Player::homeIsDue() const noexcept
{
    return due_.load(std::memory_order_relaxed) + static_cast<int>(kAhead + kViewsAhead) >=
           repeats_ + film_->firstView();
}

void Player::setHome(std::vector<std::uint32_t>& pixels)
{
    if (pixels.size() != static_cast<std::size_t>(kWidth) * kHeight)
        return;
    homeGiven_ = true;
    {
        const std::lock_guard lock(mutex_);
        homeNext_.swap(pixels);
        homeIsNew_ = true;
    }
    work_.notify_all();
}

// --- the workers ---

// Takes band after band of the picture that is being mixed, until none is left. The lock is held before and after.
void Player::mixBands(Mixer& mixer, std::unique_lock<std::mutex>& lock)
{
    while (mixing_.next < kHeight)
    {
        const auto band = mixing_;
        mixing_.next += kBand;
        ++mixing_.busy;
        lock.unlock();
        mixer.mixRows(*band.picture, band.home, band.frame->pixels, band.mirrored, band.next, band.next + kBand);
        lock.lock();
        --mixing_.busy;
    }
    if (mixing_.busy == 0)
        work_.notify_all();
}

// Until `ready`, helps to mix. False at the end.
template <typename Ready> bool Player::mixUntil(Mixer& mixer, std::unique_lock<std::mutex>& lock, Ready ready)
{
    for (;;)
    {
        work_.wait(lock, [&] { return stop_ || ready() || mixing_.next < kHeight; });
        if (stop_)
            return false;
        if (ready())
            return true;
        mixBands(mixer, lock);
    }
}

// The newest Home, in the screen's colours; waits for its time and for the first. False at the end.
bool Player::takeHome(const HomeView& view, Mixer& mixer)
{
    bool fresh = false;
    {
        std::unique_lock lock(mutex_);
        if (! mixUntil(mixer, lock, [this] { return homeIsDue() && (homeIsNew_ || ! home_.empty()); }))
            return false;
        fresh = std::exchange(homeIsNew_, false);
        if (fresh)
            std::swap(home_, homeNext_);
    }
    if (fresh)
        view.prepareHome(home_);
    return true;
}

void Player::playPictures()
{
    // Project loading and the film used to compete for the stick throughout playback. Finish the reads while
    // starting up, outside the lock. The UI retains its short first-frame deadline if the stick cannot keep up.
    const auto start = base::os::monotonicNs();
    if (! film_->preload(stop_))
    {
        if (! stop_)
            fail("cannot buffer the film");
        return;
    }
    {
        const std::lock_guard lock(mutex_);
        buffered_ = true;
    }
    work_.notify_all();
    APP_LOG_INFO("film", "buffered in %.0f ms", static_cast<double>(base::os::monotonicNs() - start) / 1e6);
    Mixer mixer(kWidth, kHeight, sixteenBit_);
    VideoDecoder decoder(kWidth, kHeight);
    std::array<Planes, 2> planes; // each picture is told from the one before
    for (auto& p : planes)
        p.allocate(kWidth, kHeight);
    // The queue under the launcher used to hold only repeated static. Decode one new source picture per
    // slot, including the first motion, while the mixer cycles through the static. The worker can prepare
    // one picture past the queue. Keep the last reference until the decoder has switched to the normal pair.
    const int lead = repeats_ > 0 ? std::min(film_->firstView(), static_cast<int>(kAhead) + 1) : 0;
    std::vector<Planes> opening(static_cast<std::size_t>(lead));
    int unseen = 0; // pictures left out one after another
    for (int number = 0; number < shown(); ++number)
    {
        const int picture = number < repeats_ ? number % film_->still() : number - repeats_;
        const bool mirrored = number < repeats_ && number / film_->still() % 2 != 0;
        auto& now = picture < lead ? opening[static_cast<std::size_t>(picture)] : planes[static_cast<std::size_t>(number % 2)];
        if (number < lead || picture >= lead)
        {
            auto& target = number < lead ? opening[static_cast<std::size_t>(number)] : now;
            if (number < lead)
                target.allocate(kWidth, kHeight);
            if (! decoder.decode(film_->pictureData(number < lead ? number : picture), target))
            {
                fail("a picture cannot be read");
                return;
            }
            if (picture == lead)
                opening.clear();
        }
        View* view = nullptr;
        if (picture >= film_->firstView())
        {
            std::unique_lock lock(mutex_);
            work_.wait(lock, [this] { return stop_ || ! readyViews_.empty(); });
            if (stop_)
                return;
            view = readyViews_.front();
            readyViews_.pop_front();
        }
        const auto giveBack = [this, view]
        {
            if (view == nullptr)
                return;
            {
                const std::lock_guard lock(mutex_);
                freeViews_.push_back(view);
            }
            work_.notify_all();
        };
        // Behind the clock, only what the next picture needs is done; but one in three is shown, however late.
        if ((number < due_.load(std::memory_order_relaxed) && unseen < 2) || (view != nullptr && view->leftOut))
        {
            ++unseen;
            giveBack();
            continue;
        }
        unseen = 0;
        Frame* frame = nullptr;
        {
            std::unique_lock lock(mutex_);
            work_.wait(lock, [this] { return stop_ || (readyFrames_.size() < kAhead && ! freeFrames_.empty()); });
            if (stop_)
                return;
            frame = freeFrames_.front();
            freeFrames_.pop_front();
        }
        frame->pixels.resize(static_cast<std::size_t>(kWidth) * kHeight);
        frame->number = number;
        {
            std::unique_lock lock(mutex_);
            mixing_ = {&now, view != nullptr ? &view->home : nullptr, frame, mirrored, 0, 0};
            work_.notify_all();
            mixBands(mixer, lock);
            work_.wait(lock, [this] { return mixing_.busy == 0; }); // also at the end: the other thread uses `now`
            readyFrames_.push_back(frame);
        }
        giveBack();
    }
}

void Player::playViews()
{
    {
        std::unique_lock lock(mutex_);
        work_.wait(lock, [this] { return stop_ || buffered_; });
        if (stop_)
            return;
    }
    HomeView look(kWidth, kHeight, sixteenBit_);
    Mixer mixer(kWidth, kHeight, sixteenBit_);
    VideoDecoder decoder(kWidth, kHeight);
    std::array<Planes, 2> planes;
    for (auto& p : planes)
        p.allocate(kWidth, kHeight);
    int leftOut = 0; // one after another
    for (int picture = film_->firstView(); picture < film_->pictures(); ++picture)
    {
        auto& now = planes[static_cast<std::size_t>(picture % 2)];
        if (! decoder.decode(film_->viewData(picture), now))
        {
            fail("a view cannot be read");
            return;
        }
        View* view = nullptr;
        {
            std::unique_lock lock(mutex_);
            if (! mixUntil(mixer, lock, [this] { return ! freeViews_.empty(); }))
                return;
            view = freeViews_.front();
            freeViews_.pop_front();
        }
        // Behind the clock, as the pictures' thread does it.
        view->leftOut = repeats_ + picture < due_.load(std::memory_order_relaxed) && leftOut < 2;
        leftOut = view->leftOut ? leftOut + 1 : 0;
        if (! view->leftOut)
        {
            if (! takeHome(look, mixer))
                return;
            look.look(now, home_, film_->reach(picture), view->home);
        }
        {
            const std::lock_guard lock(mutex_);
            readyViews_.push_back(view);
        }
        work_.notify_all();
    }
    std::unique_lock lock(mutex_);
    mixUntil(mixer, lock, [] { return false; });
}
} // namespace gui::film
