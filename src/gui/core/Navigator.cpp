#include "gui/core/Navigator.h"

#include <algorithm>

namespace gui
{
namespace
{
bool isPeerTab(std::string_view a, std::string_view b) noexcept
{
    if (a == b)
        return false;
    const auto isMeter = [](std::string_view id) {
        return id == "mixer.meter" || id == "mixer.image" || id == "mixer.tuner" || id == "mixer.spectrum";
    };
    if (isMeter(a) && isMeter(b))
        return true;
    constexpr std::string_view kCcTabs[] = {"track.cc1", "track.cc2", "track.cc3", "track.cc4"};
    const auto isCc = [&](std::string_view id) {
        return std::find(std::begin(kCcTabs), std::end(kCcTabs), id) != std::end(kCcTabs);
    };
    return isCc(a) && isCc(b);
}
} // namespace

Navigator::Navigator(const ScreenRegistry& screens) : screens_(screens)
{
    setCurrent(resolve(kRoot), 0);
}

const ScreenSpec* Navigator::parentOf(const ScreenSpec* s) const
{
    return s == nullptr || s->parent.empty() ? nullptr : resolve(s->parent);
}

void Navigator::setCurrent(const ScreenSpec* s, int direction)
{
    if (s == nullptr)
        return;
    current_ = s;
    direction_ = direction;
    ++changes_;
    std::array<const ScreenSpec*, kMaxDepth> chain {};
    std::size_t n = 0;
    for (const ScreenSpec* c = s; c != nullptr && n < kMaxDepth; c = parentOf(c))
        chain[n++] = c;
    depth_ = n;
    for (std::size_t i = 0; i < n; ++i)
    {
        titles_[i] = chain[n - 1 - i]->title;
        ids_[i] = chain[n - 1 - i]->id;
    }
}

bool Navigator::open(std::string_view id, int returnTrack)
{
    if (const auto* s = resolve(id))
    {
        if (s == current_)
            return true;
        returnFromHome_ = nullptr;
        lastReturnTrack_ = 0;
        int dir = 0;
        std::size_t cycleIdx = historyCount_;
        for (std::size_t i = 0; i < historyCount_; ++i)
            if (history_[i].screen == s)
            {
                cycleIdx = i;
                break;
            }
        if (cycleIdx < historyCount_)
        {
            historyCount_ = cycleIdx;
            dir = -1;
        }
        else if (current_ != nullptr && isPeerTab(current_->id, s->id))
        {
            dir = 0;
        }
        else if (current_ != nullptr && ! current_->transient)
        {
            if (historyCount_ == kMaxHistory)
            {
                for (std::size_t i = 1; i < kMaxHistory; ++i)
                    history_[i - 1] = history_[i];
                --historyCount_;
            }
            history_[historyCount_++] = {current_, returnTrack};
            for (const ScreenSpec* c = s; c != nullptr; c = parentOf(c))
                if (c == current_)
                {
                    dir = 1;
                    break;
                }
        }
        else if (returnTrack > 0 && historyCount_ > 0) // past a transient screen: its parent gets the track back
            history_[historyCount_ - 1].returnTrack = returnTrack;
        if (presenter_ != nullptr)
            presenter_->dismissAll();
        setCurrent(s, dir);
        return true;
    }
    return presenter_ != nullptr && presenter_->present(id);
}

void Navigator::back()
{
    lastReturnTrack_ = 0;
    if (presenter_ != nullptr && presenter_->popupOpen())
    {
        presenter_->dismissTop();
        return;
    }
    if (current_ == nullptr)
        return;
    if (current_->id == kRoot)
    {
        if (returnFromHome_ != nullptr)
        {
            const ScreenSpec* target = returnFromHome_;
            returnFromHome_ = nullptr;
            historyCount_ = 0;
            history_[historyCount_++] = {current_, 0};
            setCurrent(target, 1);
        }
        return;
    }
    if (historyCount_ > 0)
    {
        const HistoryEntry prev = history_[--historyCount_];
        lastReturnTrack_ = prev.returnTrack;
        setCurrent(prev.screen, -1);
        return;
    }
    if (! current_->parent.empty())
        setCurrent(parentOf(current_), -1);
}

void Navigator::backTo(std::string_view id)
{
    const auto* s = resolve(id);
    if (s == nullptr)
        return back();
    lastReturnTrack_ = 0;
    // Not visited: it takes the current screen's place, so its own BACK goes where this screen's would have gone.
    for (std::size_t i = historyCount_; i-- > 0;)
        if (history_[i].screen == s)
            historyCount_ = i;
    setCurrent(s, -1);
}

void Navigator::home()
{
    lastReturnTrack_ = 0;
    if (presenter_ != nullptr)
        presenter_->dismissAll();
    const auto* root = resolve(kRoot);
    if (root != nullptr && root != current_)
    {
        returnFromHome_ = current_ != nullptr && current_->transient ? parentOf(current_) : current_;
        historyCount_ = 0;
        setCurrent(root, 0);
    }
    else if (current_ == root)
    {
        returnFromHome_ = nullptr;
    }
}

void Navigator::forget(std::string_view id)
{
    const auto end = history_.begin() + static_cast<std::ptrdiff_t>(historyCount_);
    const auto at = std::find_if(history_.begin(), end, [id](const HistoryEntry& e) { return e.screen->id == id; });
    if (at == end)
        return;
    std::copy(at + 1, end, at);
    --historyCount_;
}

const ScreenSpec* Navigator::backTarget() const noexcept
{
    if (current_ == nullptr)
        return nullptr;
    if (current_->id == kRoot)
        return returnFromHome_;
    if (historyCount_ > 0)
        return history_[historyCount_ - 1].screen;
    return parentOf(current_);
}

const ScreenSpec& Navigator::current() const
{
    static const ScreenSpec empty {.id = {},
                                   .title = {},
                                   .parent = {},
                                   .body = BodyTemplate::Full,
                                   .contextBar = ContextBarKind::Menu,
                                   .rail = {},
                                   .bodyComponent = {},
                                   .strip = {}};
    return current_ != nullptr ? *current_ : empty;
}

int Navigator::focusOf(std::string_view id) const noexcept
{
    for (std::size_t i = 0; i < memoryCount_; ++i)
        if (memory_[i].id == id)
            return memory_[i].focus;
    return -1;
}

void Navigator::rememberFocus(int focus) noexcept
{
    if (current_ == nullptr)
        return;
    for (std::size_t i = 0; i < memoryCount_; ++i)
        if (memory_[i].id == current_->id)
        {
            memory_[i].focus = focus;
            return;
        }
    if (memoryCount_ < memory_.size())
        memory_[memoryCount_++] = {current_->id, focus};
}
} // namespace gui
