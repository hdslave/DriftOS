#include "plugin/lv2/Metadata.h"
#include "plugin/scan/SearchFolder.h"

#include "base/os/File.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"

#include <lv2/atom/atom.h>
#include <lv2/buf-size/buf-size.h>
#include <lv2/core/lv2.h>
#include <lv2/midi/midi.h>
#include <lv2/options/options.h>
#include <lv2/time/time.h>
#include <lv2/urid/urid.h>
#include <lv2/worker/worker.h>
#include <serd/serd.h>

#include <algorithm>
#include <set>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <memory>
#include <unordered_map>
#include <unordered_set>

namespace plugin::lv2
{
namespace
{
namespace fs = std::filesystem;
constexpr const char* kType = "http://www.w3.org/1999/02/22-rdf-syntax-ns#type";
constexpr const char* kSeeAlso = "http://www.w3.org/2000/01/rdf-schema#seeAlso";
constexpr const char* kLabel = "http://www.w3.org/2000/01/rdf-schema#label";
constexpr const char* kName = "http://usefulinc.com/ns/doap#name";
constexpr std::size_t kMaxMetadataBytes = 4 * 1024 * 1024;
constexpr std::size_t kMaxTriples = 32768;
constexpr std::size_t kMaxFiles = 128;
constexpr std::uint32_t kMaxPorts = 256;

const uint8_t* utf8(const char* s) noexcept
{
    return reinterpret_cast<const uint8_t*>(s);
}

struct Graph
{
    using Edges = std::unordered_multimap<std::string, std::string>;
    std::unordered_map<std::string, Edges> nodes;
    std::vector<std::string> binaries;
    std::vector<std::string> includes;
    std::size_t count = 0;
    SerdEnv* env = nullptr;

    std::string expand(const SerdNode* node) const
    {
        if (node->type == SERD_LITERAL || node->type == SERD_BLANK)
        {
            const std::string value(reinterpret_cast<const char*>(node->buf), node->n_bytes);
            return node->type == SERD_BLANK ? "_:" + value : value;
        }
        auto expanded = serd_env_expand_node(env, node);
        if (expanded.buf == nullptr)
            return {};
        const std::string value(reinterpret_cast<const char*>(expanded.buf), expanded.n_bytes);
        serd_node_free(&expanded);
        return value;
    }

    static SerdStatus statement(void* self, SerdStatementFlags, const SerdNode*, const SerdNode* subject,
                                const SerdNode* predicate, const SerdNode* object, const SerdNode*, const SerdNode*)
    {
        auto& graph = *static_cast<Graph*>(self);
        if (++graph.count > kMaxTriples)
            return SERD_ERR_BAD_SYNTAX;
        auto s = graph.expand(subject);
        auto p = graph.expand(predicate);
        auto o = graph.expand(object);
        auto& edges = graph.nodes[s];
        const auto [first, last] = edges.equal_range(p);
        if (std::any_of(first, last, [&](const auto& entry) { return entry.second == o; }))
            return SERD_SUCCESS;
        if (p == LV2_CORE__binary && first == last)
            graph.binaries.push_back(s);
        if (p == kSeeAlso)
            graph.includes.push_back(o);
        edges.emplace(std::move(p), std::move(o));
        return SERD_SUCCESS;
    }

    static SerdStatus base(void* self, const SerdNode* uri)
    {
        return serd_env_set_base_uri(static_cast<Graph*>(self)->env, uri);
    }

    static SerdStatus prefix(void* self, const SerdNode* name, const SerdNode* uri)
    {
        return serd_env_set_prefix(static_cast<Graph*>(self)->env, name, uri);
    }

    bool read(const fs::path& path, std::size_t fileNumber, std::size_t& bytes)
    {
        auto text = base::os::readFile(path.string(), kMaxMetadataBytes - bytes);
        if (! text || std::find(text.value().begin(), text.value().end(), std::byte{}) != text.value().end())
            return false;
        bytes += text.value().size();
        text.value().push_back(std::byte{});
        auto uri = serd_node_new_file_uri(utf8(path.c_str()), nullptr, nullptr, true);
        env = serd_env_new(&uri);
        serd_node_free(&uri);
        auto* reader = serd_reader_new(SERD_TURTLE, this, nullptr, base, prefix, statement, nullptr);
        const auto blankPrefix = "f" + std::to_string(fileNumber) + "_";
        serd_reader_add_blank_prefix(reader, utf8(blankPrefix.c_str()));
        serd_reader_set_error_sink(reader, [](void*, const SerdError*) { return SERD_SUCCESS; }, nullptr);
        const auto status = serd_reader_read_string(reader, reinterpret_cast<const uint8_t*>(text.value().data()));
        serd_reader_free(reader);
        serd_env_free(env);
        env = nullptr;
        return status == SERD_SUCCESS && count <= kMaxTriples;
    }

    const Edges& edges(const std::string& s) const
    {
        static const Edges empty;
        const auto it = nodes.find(s);
        return it != nodes.end() ? it->second : empty;
    }
};

std::string property(const Graph::Edges& edges, const char* key)
{
    const auto it = edges.find(key);
    return it == edges.end() ? std::string{} : it->second;
}

bool has(const Graph::Edges& edges, const char* key, std::string_view value)
{
    const auto [it, end] = edges.equal_range(key);
    return std::any_of(it, end, [value](const auto& entry) { return entry.second == value; });
}

template <typename T> T number(const Graph::Edges& edges, const char* key, T fallback)
{
    const auto str = property(edges, key);
    if (str.empty())
        return fallback;
    const char* start = str.c_str() + (str.front() == '+' ? 1 : 0);
    T value{};
    const auto parsed = std::from_chars(start, str.data() + str.size(), value);
    return parsed.ec == std::errc{} && parsed.ptr == str.data() + str.size() ? value : fallback;
}

fs::path localFile(const fs::path& root, const std::string& uri)
{
    if (! uri.starts_with("file://"))
        return {};
    uint8_t* host = nullptr;
    const std::unique_ptr<uint8_t, decltype(&serd_free)> path(serd_file_uri_parse(utf8(uri.c_str()), &host), serd_free);
    const std::unique_ptr<uint8_t, decltype(&serd_free)> hostname(host, serd_free);
    if (! path || (hostname && *hostname != 0))
        return {};
    std::error_code ec;
    const auto canon = fs::canonical(reinterpret_cast<const char*>(path.get()), ec);
    if (ec || ! fs::is_regular_file(canon, ec))
        return {};
    const auto relative = canon.lexically_relative(root);
    return relative.empty() || *relative.begin() == ".." ? fs::path{} : canon;
}

Port readPort(const Graph::Edges& data)
{
    Port p;
    p.index = number<std::uint32_t>(data, LV2_CORE__index, kMaxPorts);
    p.input = has(data, kType, LV2_CORE__InputPort);
    const bool directional = p.input != has(data, kType, LV2_CORE__OutputPort);
    p.optional = has(data, LV2_CORE__portProperty, LV2_CORE__connectionOptional);
    if (directional && has(data, kType, LV2_CORE__AudioPort))
        p.type = PortType::Audio;
    else if (directional && has(data, kType, LV2_CORE__ControlPort))
        p.type = PortType::Control;
    else if (directional && has(data, kType, LV2_ATOM__AtomPort) && has(data, LV2_ATOM__bufferType, LV2_ATOM__Sequence))
        p.type = PortType::Sequence;
    p.time = has(data, LV2_ATOM__supports, LV2_TIME__Position);
    p.midi = has(data, LV2_ATOM__supports, LV2_MIDI__MidiEvent);
    p.toggled = has(data, LV2_CORE__portProperty, LV2_CORE__toggled);
    p.stepped = p.toggled || has(data, LV2_CORE__portProperty, LV2_CORE__integer);
    p.symbol = property(data, LV2_CORE__symbol);
    p.name = property(data, LV2_CORE__name);
    if (p.name.empty())
        p.name = p.symbol;
    p.minimum = number<float>(data, LV2_CORE__minimum, 0);
    p.maximum = number<float>(data, LV2_CORE__maximum, 1);
    if (! std::isfinite(p.minimum) || ! std::isfinite(p.maximum) || p.minimum > p.maximum)
    {
        p.minimum = 0;
        p.maximum = 1;
    }
    if (p.toggled)
    {
        p.minimum = 0;
        p.maximum = 1;
    }
    else if (p.stepped)
    {
        const float first = std::ceil(p.minimum);
        const float last = std::floor(p.maximum);
        if (first <= last)
        {
            p.minimum = first;
            p.maximum = last;
        }
        else
            p.stepped = false;
    }
    p.initial = number<float>(data, LV2_CORE__default, p.minimum);
    p.initial = std::isfinite(p.initial) ? std::clamp(p.initial, p.minimum, p.maximum) : p.minimum;
    if (p.stepped)
        p.initial = std::round(p.initial);
    return p;
}
} // namespace

std::vector<std::string> defaultSearchPaths()
{
    std::vector<std::string> out;
    if (auto paths = base::os::environment("LV2_PATH"); paths && ! paths->empty())
    {
        std::string_view remaining(*paths);
        while (! remaining.empty())
        {
            const auto split = remaining.find(':');
            if (split != 0)
                out.emplace_back(remaining.substr(0, split));
            if (split == std::string_view::npos)
                break;
            remaining.remove_prefix(split + 1);
        }
    }
    out.push_back(base::os::homeDirectory() + "/.lv2");
    out.emplace_back("/usr/local/lib/lv2");
    out.emplace_back("/usr/lib/lv2");
    return out;
}

std::vector<std::string> findBundles(const std::vector<std::string>& paths, const fs::path& excludedFolder)
{
    std::vector<std::string> out;
    std::unordered_set<std::string> seen;
    const auto add = [&](const fs::path& path)
    {
        std::error_code ec;
        const auto canonical = fs::canonical(path, ec);
        if (! ec && ! scan::containsPath(excludedFolder, canonical) &&
            fs::is_regular_file(canonical / "manifest.ttl", ec) && seen.insert(canonical.string()).second)
            out.push_back(canonical.string());
    };
    for (const auto& path : paths)
    {
        std::error_code ec;
        const auto root = fs::canonical(path, ec);
        if (ec || scan::containsPath(excludedFolder, root))
            continue;
        if (root.extension() == ".lv2" || fs::path(path).extension() == ".lv2")
        {
            add(root);
            continue;
        }
        std::vector<fs::path> bundles;
        for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
             ! ec && it != end; it.increment(ec))
        {
            if (it->path() == excludedFolder || it->path().filename().native().starts_with('.'))
            {
                it.disable_recursion_pending();
                continue;
            }
            if (it.depth() >= 4)
                it.disable_recursion_pending();
            if (it->path().extension() == ".lv2" && it->is_directory(ec))
            {
                bundles.push_back(it->path());
                it.disable_recursion_pending();
            }
        }
        std::sort(bundles.begin(), bundles.end());
        for (const auto& bundle : bundles)
            add(bundle);
    }
    return out;
}

base::Result<std::vector<Description>> readBundle(const std::string& path)
{
    using R = base::Result<std::vector<Description>>;
    std::error_code ec;
    const auto root = fs::canonical(path, ec);
    if (ec)
        return R::failure("Cannot open the LV2 bundle", path);
    const auto manifest = fs::canonical(root / "manifest.ttl", ec);
    if (ec || manifest.parent_path() != root || ! fs::is_regular_file(manifest, ec))
        return R::failure("Cannot open the LV2 manifest", path);
    Graph graph;
    std::size_t bytes = 0;
    if (! graph.read(manifest, 0, bytes))
        return R::failure("Cannot read LV2 metadata", manifest.string());
    std::unordered_set<std::string> read{manifest.string()};
    for (std::size_t i = 0; i < graph.includes.size(); ++i)
    {
        const auto file = localFile(root, graph.includes[i]);
        if (file.empty() || file.extension() != ".ttl" || ! read.insert(file.string()).second)
            continue;
        if (read.size() > kMaxFiles || ! graph.read(file, read.size(), bytes))
            return R::failure("Cannot read LV2 metadata", file.string());
    }

    std::vector<Description> descriptors;
    for (const auto& uri : graph.binaries)
    {
        if (uri.empty() || uri.starts_with("_:"))
            continue;
        const auto& data = graph.edges(uri);
        const auto binary = localFile(root, property(data, LV2_CORE__binary));
        if (binary.empty())
            continue;
        Description desc;
        desc.uri = uri;
        desc.bundle = root.string();
        desc.binary = binary.string();
        desc.name = property(data, kName);
        if (desc.name.empty())
            desc.name = property(data, kLabel);
        if (desc.name.empty())
            desc.name = uri;
        if (data.contains(LV2_CORE__minorVersion) || data.contains(LV2_CORE__microVersion))
            desc.version = std::to_string(number<std::uint32_t>(data, LV2_CORE__minorVersion, 0)) + "." +
                           std::to_string(number<std::uint32_t>(data, LV2_CORE__microVersion, 0));
        desc.worker = has(data, LV2_CORE__extensionData, LV2_WORKER__interface) ||
                      has(data, LV2_CORE__requiredFeature, LV2_WORKER__schedule) ||
                      has(data, LV2_CORE__optionalFeature, LV2_WORKER__schedule);
        const auto [required, end] = data.equal_range(LV2_CORE__requiredFeature);
        for (auto it = required; it != end; ++it)
            desc.required.push_back(it->second);
        const auto [ports, last] = data.equal_range(LV2_CORE__port);
        for (auto it = ports; it != last; ++it)
        {
            auto p = readPort(graph.edges(it->second));
            if (p.type == PortType::Audio)
                ++(p.input ? desc.inputs : desc.outputs);
            desc.notes |= p.input && p.midi && p.type == PortType::Sequence;
            desc.ports.push_back(std::move(p));
        }
        std::sort(desc.ports.begin(), desc.ports.end(), [](const Port& a, const Port& b) { return a.index < b.index; });
        desc.instrument = desc.notes || has(data, kType, LV2_CORE__InstrumentPlugin) || desc.inputs == 0;
        desc.effect = desc.inputs > 0 && ! has(data, kType, LV2_CORE__InstrumentPlugin);
        descriptors.push_back(std::move(desc));
    }
    return descriptors;
}

base::Result<void> check(const Description& desc, scan::AbiPolicy abi)
{
    using R = base::Result<void>;
    if (desc.outputs < 1 || desc.outputs > 2 || desc.inputs > 2)
        return R::failure("LV2 needs mono or stereo audio ports", desc.uri);
    std::set<std::string_view> controls;
    for (std::size_t i = 0; i < desc.ports.size(); ++i)
    {
        const Port& port = desc.ports[i];
        if (port.index >= kMaxPorts || (i > 0 && desc.ports[i - 1].index == port.index))
            return R::failure("Invalid LV2 port index", desc.uri);
        if (port.input && port.type == PortType::Control &&
            (port.symbol.empty() || port.symbol.size() > 4096 || port.symbol.find('\0') != std::string::npos ||
             ! controls.insert(port.symbol).second))
            return R::failure("Invalid LV2 control symbol", port.name);
        if (port.type == PortType::Unsupported && ! port.optional)
            return R::failure("Unsupported required LV2 port", port.name);
    }
    constexpr std::string_view supported[] = {
        LV2_URID__map,        LV2_URID__unmap,      LV2_BUF_SIZE__boundedBlockLength,
        LV2_OPTIONS__options, LV2_WORKER__schedule, LV2_CORE__inPlaceBroken};
    for (const auto& feature : desc.required)
        if (std::find(std::begin(supported), std::end(supported), feature) == std::end(supported))
            return R::failure("Unsupported required LV2 feature", feature);
    const auto elf = scan::readElf(desc.binary);
    if (! elf)
        return elf.error();
    if (! elf.value().exportsSymbol("lv2_descriptor"))
        return R::failure("LV2 descriptor is missing", desc.binary);
    if (const auto* native = scan::hostElf())
    {
        abi.unit = abi.unit || native->armSoftFloat();
        return scan::checkCompatible(elf.value(), *native, abi, scan::BinaryFormat::Lv2);
    }
    if (abi.unit)
        return R::failure("The host's ARM ABI could not be checked", base::os::executablePath());
    return {};
}
} // namespace plugin::lv2
