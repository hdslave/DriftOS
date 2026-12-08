// Message-thread interface for one device's XY pad. A generation identifies the mounted instance.
#pragma once

#include "gui/core/ScreenHost.h"

#include <array>
#include <string>

namespace gui::screens
{
struct PluginXyTarget
{
    int slot = -1, scene = 0, track = 0;
    std::uint64_t generation = 0;
    friend bool operator==(const PluginXyTarget&, const PluginXyTarget&) = default;
};

struct PluginXyChoice
{
    std::uint32_t id;
    std::string name, module;
};

struct PluginXyState
{
    struct Axis
    {
        std::uint32_t id = UINT32_MAX;
        std::string_view name;
        std::string value;
        float position = 0.5f;
        bool unavailable = false;
    };
    std::string_view plugin;
    std::array<Axis, 2> axes{};
};

class PluginXySource
{
public:
    virtual ~PluginXySource() = default;
    virtual PluginXyTarget bind(int slot, int scope) const = 0;
    virtual std::uint64_t revision(PluginXyTarget) const = 0;
    virtual PluginXyState read(PluginXyTarget) const = 0;
    virtual std::vector<PluginXyChoice> choices(PluginXyTarget) const = 0;
    virtual bool assign(PluginXyTarget, int axis, std::uint32_t id) = 0;
    virtual void touchPad(PluginXyTarget, int phase, float x, float y) = 0;
};

struct PluginXyView { PluginXySource* source = nullptr; };
void registerPluginXy(ScreenRegistry&, BodyRegistry&);
} // namespace gui::screens
