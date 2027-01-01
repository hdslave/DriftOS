// Where what the player makes goes: UTILITY › SYSTEM › SAVE TO. New projects, samples, renders, scenes and presets go to
// the USB stick, or to the SP-16's internal storage when the player chose that. Which of the two DriftOS was started
// from does not matter. Its settings and recovery copies are not the player's: they stay in the data folder.
//
// There is a choice on the unit under a start menu. Without one offered() is false, and everything stays as it was.
// Message thread only: the volumes are read when asked for, so an answer is never older than the question.
#pragma once

#include "hal/System.h"

#include <algorithm>
#include <filesystem>
#include <functional>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace app
{
class SavePlace
{
public:
    static constexpr std::string_view kSetting = "storage.saveTo"; // 0 the stick, 1 the internal storage
    static constexpr std::string_view kCopySamples = "storage.copySamples"; // COPY SAMPLES INTO PROJECT: 0 off, 1 on
    static constexpr std::string_view kInsideFolder = "sp16boot";  // a start menu's folder on the internal storage
    static constexpr const char* kStickMount = "/media/usb1/sda1"; // where the SP-16 mounts the first stick
    static constexpr const char* kNoStick = "No USB stick: insert it, or set SAVE TO to INTERNAL";
    static constexpr const char* kReadOnly = "The USB stick is read-only";
    static constexpr const char* kInsideGone = "The internal storage is not available";
    static constexpr const char* kNoInternal = "INTERNAL is not available: set SAVE TO to USB STICK";

    using Volumes = std::function<std::vector<hal::Volume>()>;

    // `session`: the start menu's folder (BOOTMENU_STICK), the stick's root or kInsideFolder; empty: no start menu.
    // The configured internal mount keeps SAVE TO available while a computer owns the disk.
    explicit SavePlace(std::filesystem::path session = {}, Volumes volumes = {}, std::function<bool()> internal = {},
                       std::filesystem::path stickMount = kStickMount, std::filesystem::path internalMount = {})
        : session_(std::move(session)), stickMount_(std::move(stickMount)), volumes_(std::move(volumes)),
          internal_(std::move(internal))
    {
        if (session_.empty() || ! volumes_ || ! internal_)
            return;
        if (internalMount.is_absolute() && internalMount != internalMount.root_path())
            inside_ = internalMount / kInsideFolder;
        else
            for (const auto& v : volumes_())
                if (writableInside(v))
                    inside_ = std::filesystem::path(v.mountPoint) / kInsideFolder;
        if (session_.filename() == kInsideFolder) // started inside, also while that storage cannot be written
            inside_ = session_;
    }

    bool offered() const noexcept { return ! inside_.empty(); }
    bool startedInside() const noexcept { return offered() && session_ == inside_; }
    const std::filesystem::path& session() const noexcept { return session_; }
    // The folder on the internal storage that holds what is saved there; empty: not offered.
    const std::filesystem::path& inside() const noexcept { return inside_; }
    // The stick's root, also while it is out: for the names that projects keep of files on it.
    std::filesystem::path stickRoot() const
    {
        if (! startedInside())
            return session_;
        const auto in = stick();
        return in ? std::filesystem::path(in->mountPoint) : stickMount_;
    }

    bool toInternal() const { return offered() && internal_(); } // chosen, whether it can be written or not
    // Whether the internal storage can be written now. Unmounted, its folder is the unit's own flash: never write there.
    bool insideReady() const { return offered() && insideReady(volumes_()); }

    struct Now
    {
        std::filesystem::path root;           // the folder that new files go below; empty: nowhere, and problem says why
        std::string_view problem {};          // empty: they can be written
        std::optional<hal::Volume> stick {};  // root's, when it can come out while DriftOS runs: DriftOS started inside
    };
    Now now() const
    {
        if (! offered())
            return {session_};
        if (toInternal())
            return insideReady() ? Now {inside_} : Now {{}, kNoInternal};
        if (! startedInside())
            return {session_};
        auto found = stick();
        if (! found || found->readOnly)
            return {{}, found ? kReadOnly : kNoStick};
        const std::filesystem::path root = found->mountPoint;
        return {root, {}, std::move(found)};
    }
    // The same for a folder that was chosen earlier: its disk, and whether a file can be written there now.
    Now at(const std::filesystem::path& folder) const
    {
        if (! offered())
            return {folder};
        auto volumes = volumes_();
        if (below(folder, inside_))
            return insideReady(volumes) ? Now {inside_} : Now {{}, kInsideGone};
        if (! startedInside())
            return {session_};
        for (auto& v : volumes)
            if (v.removable && ! v.mountPoint.empty() && below(folder, v.mountPoint))
            {
                if (v.readOnly)
                    return {{}, kReadOnly};
                const std::filesystem::path root = v.mountPoint;
                return {root, {}, std::move(v)};
            }
        return {{}, kNoStick};
    }
    std::filesystem::path root() const { return now().root; }
    std::string_view problem() const { return now().problem; }

private:
    static bool below(const std::filesystem::path& folder, const std::filesystem::path& root)
    {
        const auto rest = folder.lexically_relative(root);
        return ! rest.empty() && *rest.begin() != "..";
    }
    std::optional<hal::Volume> stick() const // the first port's, else the first one that can be written
    {
        std::optional<hal::Volume> found;
        for (auto& v : volumes_())
        {
            if (! v.removable || v.mountPoint.empty())
                continue;
            const bool first = v.mountPoint == stickMount_;
            if (first || ! found || (found->readOnly && ! v.readOnly))
                found = std::move(v);
            if (first)
                break;
        }
        return found;
    }
    static bool writableInside(const hal::Volume& v)
    {
        return v.id == "internal" && ! v.readOnly && ! v.mountPoint.empty();
    }
    bool insideReady(const std::vector<hal::Volume>& volumes) const
    {
        return std::ranges::any_of(volumes, [this](const auto& v) {
            return writableInside(v) && std::filesystem::path(v.mountPoint) / kInsideFolder == inside_;
        });
    }

    std::filesystem::path session_, inside_, stickMount_;
    Volumes volumes_;
    std::function<bool()> internal_;
};
} // namespace app
