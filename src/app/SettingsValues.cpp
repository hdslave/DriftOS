#include "app/SettingsValues.h"

#include "base/Log.h"
#include "domain/SystemSettings.h"
#include "dsp/stretch/TimeStretcher.h"
#include "edit/CommandBus.h"
#include "model/BarMode.h"
#include "model/Project.h"
#include "gui/screens/utility/SettingsColumns.h"

#include <charconv>
#include <cmath>
#include <fstream>
#include <sstream>

namespace app
{
namespace utility = gui::screens::utility;

std::string_view stretchBackend(const gui::ParamSource* settings) noexcept
{
    const auto engines = dsp::stretch::backends();
    const auto index = settings ? static_cast<std::size_t>(std::lround(settings->get("audio.stretchBackend", 0))) : 0u;
    return engines[index < engines.size() ? index : 0].name;
}

int maxPatternSteps(const gui::ParamSource* settings) noexcept
{
    const auto mode = settings != nullptr && settings->spec("seq.barMode") != nullptr
                          ? model::barModeOf(static_cast<int>(std::lround(settings->get("seq.barMode", 0))))
                          : model::kDefaultBarMode;
    return model::maxSteps(mode);
}

AutosaveChoice autosaveChoice(const gui::ParamSource* settings, bool allowed,
                              std::optional<double> fixedIdleMs) noexcept
{
    AutosaveChoice c;
    if (settings != nullptr && settings->spec("settings.autosave") != nullptr)
        switch (std::lround(settings->get("settings.autosave", 0))) // OFF, 1 min, 5 min
        {
            case 0: c.on = false; break;
            case 2: c.idleMs = 300000.0; break;
            default: break;
        }
    c.on = c.on && allowed;
    c.idleMs = fixedIdleMs.value_or(c.idleMs);
    return c;
}

SceneBpmPolicy sceneBpmPolicy(const gui::ParamSource* settings) noexcept
{
    if (settings == nullptr || settings->spec("scene.bpmPolicy") == nullptr)
        return SceneBpmPolicy::Apply;
    const auto v = std::lround(settings->get("scene.bpmPolicy", 0));
    return v == 1 ? SceneBpmPolicy::Ask : v == 2 ? SceneBpmPolicy::Ignore : SceneBpmPolicy::Apply;
}

bool playsAtProjectTempo(const gui::ParamSource* settings, const model::Project& project, int scene) noexcept
{
    const auto policy = sceneBpmPolicy(settings);
    return policy == SceneBpmPolicy::Ignore ||
           (policy == SceneBpmPolicy::Ask && scene == project.settings.currentScene);
}

SettingsValues::SettingsValues(std::filesystem::path file) : file_(std::move(file))
{
    load();
}

const gui::ColumnSpec* SettingsValues::spec(std::string_view key) const
{
    const auto* s = utility::findSetting(key);
    return s != nullptr ? &s->column : nullptr;
}

float SettingsValues::get(std::string_view key, std::uint16_t scope) const
{
    const auto* s = utility::findSetting(key);
    if (s == nullptr)
        return 0;
    if (scope == 0)
        if (const auto it = sessions_.find(key); it != sessions_.end())
            return it->second;
    if (bus_ != nullptr)
        if (const auto v = domain::system::projectSetting(bus_->project(), key, scope))
            return *v;
    if (const auto it = values_.find(std::pair<std::string, std::uint16_t> {std::string(key), scope}); it != values_.end())
        return it->second;
    return s->defaultAt(scope);
}

bool SettingsValues::reset(std::string_view key, std::uint16_t scope)
{
    const auto* s = utility::findSetting(key);
    if (s == nullptr)
        return false;
    set(key, scope, s->defaultAt(scope));
    return true;
}

void SettingsValues::set(std::string_view key, std::uint16_t scope, float value)
{
    const auto* s = utility::findSetting(key);
    if (s == nullptr)
        return;
    if (scope == 0)
        if (const auto it = sessions_.find(key); it != sessions_.end())
        {
            sessions_.erase(it);
            ++revision_;
        }
    const float v = s->column.clamp(value);
    if (get(key, scope) == v)
        return;
    if (bus_ != nullptr && domain::system::setProjectSetting(*bus_, key, scope, v))
        return;
    values_[{std::string(key), scope}] = v;
    unsaved_ = true;
    ++revision_;
    save();
}

void SettingsValues::setSession(std::string_view key, float value)
{
    const auto* s = utility::findSetting(key);
    if (s == nullptr)
        return;
    const float v = s->column.clamp(value);
    if (const auto it = sessions_.find(key); it != sessions_.end() && it->second == v)
        return;
    sessions_.insert_or_assign(std::string(key), v);
    ++revision_;
}

std::string SettingsValues::text(std::string_view key) const
{
    const auto it = texts_.find(key);
    return it != texts_.end() ? it->second : std::string {};
}

void SettingsValues::setText(std::string_view key, std::string value)
{
    // One line per value in the file: no line breaks inside.
    std::erase(value, '\n');
    std::erase(value, '\r');
    if (text(key) == value)
        return;
    if (value.empty())
        texts_.erase(std::string(key));
    else
        texts_[std::string(key)] = std::move(value);
    unsaved_ = true;
    ++revision_;
    save();
}

std::vector<std::string> SettingsValues::list(std::string_view key) const
{
    std::vector<std::string> out;
    const auto all = text(key);
    std::size_t at = 0;
    while (at < all.size())
    {
        const auto tab = all.find('\t', at);
        const auto end = tab == std::string::npos ? all.size() : tab;
        if (end > at)
            out.push_back(all.substr(at, end - at));
        at = end + 1;
    }
    return out;
}

void SettingsValues::setList(std::string_view key, const std::vector<std::string>& items)
{
    std::string all;
    for (const auto& i : items)
    {
        if (i.empty() || i.find('\t') != std::string::npos)
            continue;
        all += (all.empty() ? "" : "\t") + i;
    }
    setText(key, std::move(all));
}

void SettingsValues::load()
{
    if (file_.empty())
        return;
    std::ifstream in(file_);
    std::string line;
    int skipped = 0;
    while (std::getline(in, line))
    {
        if (line.size() > 1 && line[0] == '@')
        {
            const auto space = line.find(' ');
            if (space != std::string::npos && space > 1)
                texts_[line.substr(1, space - 1)] = line.substr(space + 1);
            continue;
        }
        std::istringstream fields(line);
        std::string key;
        unsigned scope = 0;
        float value = 0;
        if (fields >> key && key.starts_with("spante."))
        {
            // Saved before the rename to DriftNet: keep the setting under its new key and rewrite the file.
            key = "driftnet." + key.substr(7);
            unsaved_ = true;
        }
        if (key.empty() || ! (fields >> scope >> value) || ! std::isfinite(value) ||
            utility::findSetting(key) == nullptr || scope > 0xffffu)
        {
            skipped += line.empty() ? 0 : 1;
            continue;
        }
        const auto* s = utility::findSetting(key);
        values_[{key, static_cast<std::uint16_t>(scope)}] = s->column.clamp(value);
    }
    // v0.0.7 saved meter.scopeTrail as its 0–7 index into 20 MS … 2 S. Adding 1 FRAME at the front shifts
    // those indices by one; the version line tells a file already in the new order from an old one.
    constexpr std::string_view kVersionKey = "settings.version", kVersion = "2";
    if (texts_.find(kVersionKey) == texts_.end())
    {
        if (const auto it = texts_.find("meter.scopeTrail"); it != texts_.end())
        {
            int old = 0;
            const auto result = std::from_chars(it->second.data(), it->second.data() + it->second.size(), old);
            if (result.ec == std::errc {} && result.ptr == it->second.data() + it->second.size() && old >= 0 &&
                old <= 7)
            {
                it->second = std::to_string(old + 1);
                unsaved_ = true;
            }
        }
        texts_[std::string(kVersionKey)] = std::string(kVersion);
    }
    if (skipped > 0)
        APP_LOG_WARN("settings", "%s: %d unknown or malformed lines ignored", file_.string().c_str(), skipped);
}

bool SettingsValues::save()
{
    if (file_.empty() || ! unsaved_)
        return true;
    texts_["settings.version"] = "2";
    std::error_code ec;
    std::filesystem::create_directories(file_.parent_path(), ec);
    const auto tmp = file_.string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        for (const auto& [k, v] : values_)
            out << k.first << ' ' << k.second << ' ' << v << '\n';
        for (const auto& [k, v] : texts_)
            out << '@' << k << ' ' << v << '\n';
        if (! out.flush())
        {
            APP_LOG_WARN("settings", "%s: not writable", tmp.c_str());
            return false;
        }
    }
    std::filesystem::rename(tmp, file_, ec);
    if (ec)
    {
        APP_LOG_WARN("settings", "%s: %s", file_.string().c_str(), ec.message().c_str());
        return false;
    }
    unsaved_ = false;
    return true;
}

bool resumesLastProject(const gui::ParamSource* settings, bool allowed) noexcept
{
    return allowed && (settings == nullptr || settings->get("project.resume", 0) >= 0.5f);
}
} // namespace app
