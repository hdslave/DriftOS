// A platform with USB sticks, for the tests of what the app writes to them.
#pragma once

#include "hal/Input.h"
#include "hal/Platform.h"

#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace
{
// The headless platform with removable volumes (USB sticks) mounted at `sticks`.
class StickPlatform final : public hal::Platform
{
public:
    StickPlatform(std::unique_ptr<hal::Platform> base, std::vector<std::filesystem::path> sticks, bool readOnly, std::filesystem::path internal = {},
                  bool internalReadOnly = true)
        : base_(std::move(base)),
          storage_(base_->storage(), std::move(sticks), readOnly, std::move(internal), internalReadOnly)
    {
    }
    std::string_view id() const noexcept override { return base_->id(); }
    std::string describe() const override { return base_->describe(); }
    hal::Capabilities caps() const noexcept override { return base_->caps(); }
    const hal::BoardProfile& board() const noexcept override { return base_->board(); }
    hal::Clock& clock() noexcept override { return base_->clock(); }
    hal::AudioSystem& audio() noexcept override { return base_->audio(); }
    hal::MidiSystem& midi() noexcept override { return base_->midi(); }
    hal::Storage& storage() noexcept override { return storage_; }
    hal::Panel* panel() noexcept override { return attached; }
    hal::Power& power() noexcept override { return base_->power(); }
    hal::Sensors& sensors() noexcept override { return thermometer ? *thermometer : base_->sensors(); }
    hal::SystemTuning& tuning() noexcept override { return base_->tuning(); }
    base::threads::ThreadMap& threadMap() noexcept override { return base_->threadMap(); }

    void insert(std::vector<std::filesystem::path> sticks) { storage_.insert(std::move(sticks)); } // {}: all out
    void mountInternal(std::filesystem::path internal) { storage_.mountInternal(std::move(internal)); } // {}: unmounted

    hal::Panel* attached = nullptr; // the test's own keys and lamps
    hal::Sensors* thermometer = nullptr; // and its own sensor

private:
    class Storage final : public hal::Storage
    {
    public:
        Storage(hal::Storage& base, std::vector<std::filesystem::path> sticks, bool readOnly, std::filesystem::path internal,
                bool internalReadOnly)
            : base_(base), sticks_(std::move(sticks)), readOnly_(readOnly), internal_(std::move(internal)),
              internalReadOnly_(internalReadOnly)
        {
        }
        hal::StoragePaths paths() const override { return base_.paths(); }
        std::vector<hal::Volume> volumes() override
        {
            std::vector<hal::Volume> out;
            if (! internal_.empty())
                out.push_back({"internal", "INTERNAL", internal_.string(), "ext4", false, internalReadOnly_});
            for (std::size_t i = 0; i < sticks_.size(); ++i)
            {
                hal::Volume v;
                v.id = "sd" + std::string(1, static_cast<char>('a' + i)) + "1";
                v.label = sticks_[i].filename() == v.id ? v.id : "STICK " + std::to_string(i + 1);
                v.mountPoint = sticks_[i].string();
                v.fileSystem = "vfat";
                v.removable = true;
                v.readOnly = readOnly_;
                out.push_back(std::move(v));
            }
            return out;
        }

        void insert(std::vector<std::filesystem::path> sticks) { sticks_ = std::move(sticks); }
        void mountInternal(std::filesystem::path internal) { internal_ = std::move(internal); }

    private:
        hal::Storage& base_;
        std::vector<std::filesystem::path> sticks_;
        bool readOnly_;
        std::filesystem::path internal_;
        bool internalReadOnly_;
    };
    std::unique_ptr<hal::Platform> base_;
    Storage storage_;
};
} // namespace
