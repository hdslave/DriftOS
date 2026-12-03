#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace services::library { class Workers; }

namespace app
{
bool visibleFilesEntry(const std::filesystem::directory_entry& entry);

// Only drawn rows request counts. Each view admits one background directory scan at a time.
class FolderCounts
{
public:
    enum class View { Files, Browse, LibraryRoot };
    using Cell = std::shared_ptr<std::string>;

    std::string_view label(Cell&, const std::filesystem::path&, View, services::library::Workers&,
                           std::function<void()> redraw, std::string_view prefix = {});

private:
    std::shared_ptr<bool> busy_ = std::make_shared<bool>(false); // message thread only
};
} // namespace app
