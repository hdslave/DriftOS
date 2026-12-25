// What EMBER16 does to a stock project when it saves one, in as much as DriftOS has to understand it: its own settings
// stay in the tree as extra properties and nodes, and a copy of all of them goes to <name>.prj.sp16x with a hash of each
// scene, track and pattern as stock firmware would see it. Written for the tests from the file format alone.
#pragma once

#include "services/interop/sp16/ValueTreeCodec.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace ember_test
{
using services::interop::sp16::Node;
using services::interop::sp16::Var;

// The node at "SceneData0/TrackData1/LfoData", made when it is not there.
inline Node& at(Node& root, std::string_view path)
{
    auto* node = &root;
    while (! path.empty())
    {
        const auto end = std::min(path.find('/'), path.size());
        const auto name = path.substr(0, end);
        auto found = std::find_if(node->children.begin(), node->children.end(), [&](const Node& c) { return c.type == name; });
        if (found == node->children.end())
            found = node->children.insert(found, Node {std::string(name), {}, {}});
        node = &*found;
        path.remove_prefix(std::min(end + 1, path.size()));
    }
    return *node;
}

inline void set(Node& node, std::string_view name, Var value)
{
    for (auto& [key, old] : node.props)
        if (key == name)
        {
            old = std::move(value);
            return;
        }
    node.props.emplace_back(std::string(name), std::move(value));
}

inline void remove(Node& node, std::string_view name)
{
    std::erase_if(node.props, [&](const auto& p) { return p.first == name; });
    std::erase_if(node.children, [&](const auto& c) { return c.type == name; });
}

// The names in these tests that a stock file does not have.
inline bool extra(std::string_view name)
{
    return name.starts_with("sp16") || name.starts_with("Sp16") || name.starts_with("driftos") || name == "masterKey" ||
           name == "InsertFx2" || name == "destination2" || name == "depth2" || name == "keyFollow";
}

inline bool unit(std::string_view parent, std::string_view name)
{
    if (parent.empty())
        return name.starts_with("SceneData") || name.starts_with("ArrangementData");
    return parent.starts_with("SceneData") && parent.find('/') == std::string_view::npos &&
           (name.starts_with("TrackData") || name.starts_with("PatternData"));
}

struct Hash
{
    std::uint64_t value = 1469598103934665603ull;
    void byte(unsigned char b) { value = (value ^ b) * 1099511628211ull; }
    void text(std::string_view s)
    {
        for (const char c : s)
            byte(static_cast<unsigned char>(c));
        byte(0);
    }
};

inline void describe(const Node& node, const std::string& path, Hash& hash, Node& prints, Node& extras)
{
    hash.text(node.type);
    for (const auto& [name, value] : node.props)
    {
        if (extra(name))
        {
            extras.children.push_back(
                {"P", {{"p", Var::ofString(path)}, {"k", Var::ofString(name)}, {"v", value}}, {}});
            continue;
        }
        if (path.empty() && (name == "projectFilePath" || name == "sceneIndex" || name == "patternIndex"))
            continue;
        hash.text(name);
        for (const auto b : services::interop::sp16::encodeVar(value))
            hash.byte(std::to_integer<unsigned char>(b));
    }
    int index = 0;
    for (const auto& c : node.children)
    {
        const auto position = index++;
        if (extra(c.type))
        {
            extras.children.push_back({"N", {{"p", Var::ofString(path)}, {"at", Var::ofInt(position)}}, {c}});
            continue;
        }
        const auto next = path.empty() ? c.type : path + "/" + c.type;
        if (! unit(path, c.type))
        {
            describe(c, next, hash, prints, extras);
            continue;
        }
        Hash own;
        describe(c, next, own, prints, extras);
        char text[20];
        std::snprintf(text, sizeof text, "%llx", static_cast<unsigned long long>(own.value));
        prints.children.push_back({"U", {{"n", Var::ofString(next)}, {"h", Var::ofString(text)}}, {}});
    }
}

// The <name>.prj.sp16x that goes with `project`.
inline std::vector<std::byte> sidecar(const Node& project)
{
    Node prints {"Fp", {}, {}}, extras {"Ex", {}, {}};
    Hash root;
    describe(project, {}, root, prints, extras);
    char text[20];
    std::snprintf(text, sizeof text, "%llx", static_cast<unsigned long long>(root.value));
    prints.children.push_back({"U", {{"n", Var::ofString("")}, {"h", Var::ofString(text)}}, {}});
    return services::interop::sp16::writeContainer({"Sp16xSidecar", {{"v", Var::ofInt(1)}}, {std::move(prints), std::move(extras)}});
}

// Stock firmware saves only what it knows.
inline void stripForStock(Node& node)
{
    std::erase_if(node.props, [](const auto& p) { return extra(p.first); });
    std::erase_if(node.children, [](const auto& c) { return extra(c.type); });
    for (auto& c : node.children)
        stripForStock(c);
}
} // namespace ember_test
