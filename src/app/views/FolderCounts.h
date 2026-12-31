#pragma once

#include "services/library/SampleLibrary.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace app
{
bool visibleFilesEntry(const std::filesystem::directory_entry& entry);

// Only drawn rows request counts. Each view admits one background directory scan at a time.
class FolderCounts
{
public:
    enum class View { Files, Browse, LibraryRoot };
    using Cell = std::shared_ptr<std::string>;

    // `older`: the other places of a library folder (SampleLibrary's Entry::older).
    std::string_view label(Cell&, const std::filesystem::path&, View, services::library::Workers&,
                           std::function<void()> redraw, std::string_view prefix = {},
                           std::span<const std::filesystem::path> older = {}, services::library::BrowseFiles files = {});

private:
    std::shared_ptr<bool> busy_ = std::make_shared<bool>(false); // message thread only
};
} // namespace app
