#pragma once

#include "midi/Guides.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace midi
{
struct PresetControl
{
    GuideControl::Type type = GuideControl::Type::Cc7;
    int number = 0, value = 0;
    std::string_view section, name;
};

// The compact MIDI Guide resource. Only the device index is parsed up front. A device's rows are decoded on demand.
class PresetCatalog
{
public:
    struct Device
    {
        std::string_view key, maker, name, rows;
    };

    explicit PresetCatalog(std::string data);
    PresetCatalog(const PresetCatalog&) = delete;
    PresetCatalog& operator=(const PresetCatalog&) = delete;

    const std::vector<Device>& devices() const noexcept { return devices_; }
    static std::vector<PresetControl> controls(const Device& device);

    // Item indices in browse order, with the best match first for a nonempty query. The two built-ins precede the
    // catalog's devices in browse order, and the TORAIZ AS-1 is the best of the devices that match equally well.
    static constexpr int kAs1Item = 0, kGenericItem = 1, kFirstDeviceItem = 2;
    void prepareSearch();
    void search(std::string_view query, std::vector<int>& matches);

    const Device* find(std::string_view key) const;

private:
    struct Suffix
    {
        std::string_view text;
        int item;
    };

    bool readSearchIndex(std::string_view rows);
    void buildSearchIndex();

    std::string data_;
    std::vector<Device> devices_;
    std::vector<std::size_t> devicesByKey_;
    std::string_view suppliedIndex_;
    std::vector<std::string> foldedNames_; // backing storage only for catalogs without an index
    std::vector<std::string_view> searchNames_;
    std::vector<std::string> searchModels_;
    std::vector<Suffix> suffixes_;
    std::vector<std::uint64_t> candidates_, postings_;
    std::string term_;
};
} // namespace midi
