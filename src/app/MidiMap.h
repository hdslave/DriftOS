// Project MIDI mapping. Only the message thread resolves targets, edits the draft or applies values.
#pragma once

#include "gui/core/MidiMap.h"
#include "hal/Controls.h"
#include "model/Project.h"

#include <memory>
#include <string>
#include <vector>

namespace app
{
struct AppContext;

class MidiMap final : public gui::MidiMap
{
public:
    explicit MidiMap(AppContext& context);
    ~MidiMap() override;
    void control(const hal::ControlEvent& e, double nowMs);
    void frame();

    bool active() const override { return active_; }
    std::string_view status() const override;
    int mode() const override { return mode_; }
    void cycleMode() override;
    void cancel() override;
    void finish() override { if (active_) toggle(); }
    Mark mark(std::string_view key, std::uint16_t scope) const override;
    void tap(std::string_view key, std::uint16_t scope, std::string_view label) override;

private:
    using Links = std::vector<model::MidiLearn>;
    void toggle();
    void refresh();
    void route();
    void learn(int slot, int channel, int cc);
    void apply(std::size_t index);
    AppContext& ctx_;
    Links saved_, draft_;
    struct Dispatch;
    std::unique_ptr<Dispatch> dispatch_;
    int lastSlot_ = -1, lastChannel_ = 0, lastCc_ = -1;
    std::uint64_t generation_ = 0, historyState_ = ~std::uint64_t{0};
    std::uint16_t revision_ = 0;
    bool active_ = false, hasInput_ = false;
    int mode_ = 0;
    model::MidiLearn waiting_;
    std::string label_, message_, lastPortName_;
    double downMs_ = -1, lastUpMs_ = -1;
    std::uint8_t source_ = 0;
    int taps_ = 0;
};
} // namespace app
