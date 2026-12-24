#include "app/UiRouter.h"

#include "gui/core/UiState.h"

#include <algorithm>

namespace app
{
const gui::UiState* AppContext::state() const
{
    return host != nullptr ? &host->state() : nullptr;
}

void UiRouter::addCommand(std::string_view idOrPrefix, Command c)
{
    if (! idOrPrefix.empty() && idOrPrefix.back() == '.')
    {
        prefixes_.emplace_back(std::string(idOrPrefix), std::move(c));
        std::stable_sort(prefixes_.begin(), prefixes_.end(),
                         [](const auto& a, const auto& b) { return a.first.size() > b.first.size(); });
    }
    else
        exact_[std::string(idOrPrefix)] = std::move(c);
}

void UiRouter::addView(std::string_view name, View v)
{
    views_[std::string(name)] = std::move(v);
}

bool UiRouter::command(const gui::UiCommand& c) const
{
    if (const auto it = exact_.find(c.id); it != exact_.end())
        return it->second(c);
    for (const auto& [prefix, fn] : prefixes_)
        if (c.id.substr(0, prefix.size()) == prefix)
            return fn(c);
    return false;
}

bool UiRouter::hasCommand(std::string_view id) const
{
    if (exact_.contains(id))
        return true;
    return std::any_of(prefixes_.begin(), prefixes_.end(),
                       [&](const auto& p) { return id.substr(0, p.first.size()) == p.first; });
}

const void* UiRouter::view(std::string_view name) const
{
    const auto it = views_.find(name);
    return it != views_.end() && it->second ? it->second() : nullptr;
}

void UiRouter::addValues(std::string_view prefix, gui::ParamSource* source)
{
    values_.layers.emplace_back(std::string(prefix), source);
    std::stable_sort(values_.layers.begin(), values_.layers.end(),
                     [](const auto& a, const auto& b) { return a.first.size() > b.first.size(); });
}

gui::ParamSource* UiRouter::Values::find(std::string_view key) const
{
    for (const auto& [prefix, source] : layers)
        if (key.substr(0, prefix.size()) == prefix)
            return source;
    for (auto* l : owned)
        if (l->spec(key) != nullptr)
            return l;
    return fallback;
}

const gui::ColumnSpec* UiRouter::Values::spec(std::string_view key) const
{
    const auto* s = find(key);
    return s != nullptr ? s->spec(key) : nullptr;
}

float UiRouter::Values::get(std::string_view key, std::uint16_t scope) const
{
    const auto* s = find(key);
    return s != nullptr ? s->get(key, scope) : 0.0f;
}

void UiRouter::Values::set(std::string_view key, std::uint16_t scope, float value)
{
    if (auto* s = find(key))
        s->set(key, scope, value);
}

bool UiRouter::Values::reset(std::string_view key, std::uint16_t scope)
{
    auto* s = find(key);
    return s != nullptr && s->reset(key, scope);
}

bool UiRouter::Values::lockOf(std::string_view key, std::uint16_t scope, int step, float& value) const
{
    const auto* s = find(key);
    return s != nullptr && s->lockOf(key, scope, step, value);
}

void UiRouter::Values::setLock(std::string_view key, std::uint16_t scope, int step, float value)
{
    if (auto* s = find(key))
        s->setLock(key, scope, step, value);
}

void UiRouter::Values::setLocks(std::uint16_t scope, std::span<const LockEdit> edits, std::uint64_t gesture)
{
    if (edits.empty())
        return;
    auto* owner = find(edits.front().key);
    bool shared = owner != nullptr;
    for (std::size_t i = 1; shared && i < edits.size(); ++i)
        shared = find(edits[i].key) == owner;
    if (shared)
        owner->setLocks(scope, edits, gesture);
    else
        gui::ParamSource::setLocks(scope, edits, gesture);
}

void UiRouter::Values::setParams(std::uint16_t scope, std::span<const ParamEdit> edits, std::uint64_t gesture)
{
    if (edits.empty())
        return;
    auto* owner = find(edits.front().key);
    bool shared = owner != nullptr;
    for (std::size_t i = 1; shared && i < edits.size(); ++i)
        shared = find(edits[i].key) == owner;
    if (shared)
        owner->setParams(scope, edits, gesture);
    else
        gui::ParamSource::setParams(scope, edits, gesture);
}

int UiRouter::Values::clearLocks(std::string_view key, std::uint16_t scope, base::StepMask steps, bool apply)
{
    auto* s = find(key);
    return s != nullptr ? s->clearLocks(key, scope, steps, apply) : 0;
}

int UiRouter::Values::lockEndOf(std::string_view key, std::uint16_t scope, int step) const
{
    const auto* s = find(key);
    return s != nullptr ? s->lockEndOf(key, scope, step) : -1;
}

unsigned UiRouter::Values::lockEnds(std::string_view key) const
{
    const auto* s = find(key);
    return s != nullptr ? s->lockEnds(key) : 0;
}

void UiRouter::Values::setLockEnd(std::string_view key, std::uint16_t scope, int step, int mode)
{
    if (auto* s = find(key))
        s->setLockEnd(key, scope, step, mode);
}

void UiRouter::Values::setLockEnds(std::string_view key, std::uint16_t scope, base::StepMask steps, int mode)
{
    if (auto* s = find(key))
        s->setLockEnds(key, scope, steps, mode);
}

bool UiRouter::Values::columnDisabled(std::string_view key, std::uint16_t scope) const
{
    const auto* s = find(key);
    return s != nullptr && s->columnDisabled(key, scope);
}

bool UiRouter::Values::liveOf(std::string_view key, std::uint16_t scope, float& value) const
{
    const auto* s = find(key);
    if (s != nullptr && s->liveOf(key, scope, value))
        return true;
    // A layer with no keys of its own (spec() null) may still report live values of other keys: the catalogue's
    // heard track values (app/views/track/TrackLive.cpp).
    for (const auto* l : owned)
        if (l != s && l->liveOf(key, scope, value))
            return true;
    return false;
}

std::uint32_t UiRouter::Values::liveSerial() const
{
    std::uint32_t sum = 0;
    for (const auto& layer : layers)
        sum += layer.second->liveSerial();
    for (const auto* l : owned)
        sum += l->liveSerial();
    return fallback != nullptr ? sum + fallback->liveSerial() : sum;
}

std::uint32_t UiRouter::Values::liveSerialOf(std::string_view key) const
{
    std::uint32_t sum = 0;
    for (const auto& layer : layers)
        sum += layer.second->liveSerialOf(key);
    for (const auto* l : owned)
        sum += l->liveSerialOf(key);
    return fallback != nullptr ? sum + fallback->liveSerialOf(key) : sum;
}

std::uint32_t UiRouter::Values::liveSerialAt(std::string_view key, std::uint16_t scope) const
{
    std::uint32_t sum = 0;
    for (const auto& layer : layers)
        sum += layer.second->liveSerialAt(key, scope);
    for (const auto* l : owned)
        sum += l->liveSerialAt(key, scope);
    return fallback != nullptr ? sum + fallback->liveSerialAt(key, scope) : sum;
}

std::string_view UiRouter::Values::motionKey(std::string_view key, std::uint16_t scope) const
{
    const auto* s = find(key);
    return s != nullptr ? s->motionKey(key, scope) : std::string_view {};
}

void UiRouter::frame(double nowMs) const
{
    for (const auto& f : frames_)
        f(nowMs);
}
} // namespace app
