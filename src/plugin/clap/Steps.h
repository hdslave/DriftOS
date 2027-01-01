// The host side of org.sixteen.steps/1: a plug-in on its open page reads and writes the steps that play it. The page
// (app/views/track/PluginPage.cpp) offers its view of the selected track's steps while it is shown and says when they
// changed. Main thread.
#pragma once

#include <sixteen/step-focus.h>
#include <sixteen/steps.h>

#include <cstdint>
#include <span>

namespace plugin::clap
{
class Instance;

class StepSource // the steps of the plug-in's track, in the pattern on screen
{
public:
    virtual ~StepSource() = default;
    virtual bool info(sixteen_steps_info_t& out) = 0; // struct_size is the caller's and stays
    virtual bool read(std::uint32_t step, sixteen_step_t& out) = 0;
    virtual bool write(std::uint32_t first, std::span<const sixteen_step_t> values, std::uint32_t edit) = 0;
};

class Steps
{
public:
    explicit Steps(const Instance& owner) noexcept : owner_(owner) {}

    void offer(StepSource* source) noexcept; // null: the page was left
    StepSource* source() const noexcept { return source_; }
    void frame(); // once per UI frame: tells the plug-in when the steps are other ones or another one plays
    bool focus(sixteen_step_focus_t& out) const; // the part selected on the open page, if offered
    bool keeps(int played, int held) const; // `held` stays on its step when `played` comes to it; also without its page

private:
    const sixteen_plugin_steps_t* extension() const noexcept;

    const Instance& owner_;
    const sixteen_plugin_steps_t* plugin_ = nullptr; // while its page is shown, if it wants to hear of changes
    const sixteen_plugin_step_focus_t* focus_ = nullptr;
    StepSource* source_ = nullptr;
    std::uint32_t told_ = 0;
    std::int32_t toldPlaying_ = -1;
    bool telling_ = false; // it has not heard of these steps yet
};
} // namespace plugin::clap
