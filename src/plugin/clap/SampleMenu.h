// The host side of org.sixteen.sample-menu/1: a plug-in on its open page asks for the host's own sample menu (BROWSE)
// and is handed the files the player loads there. The page (app/views/track/PluginPage.cpp) offers the menu while it is
// shown and takes the request after the plug-in's call has returned, so a screen never opens inside that call.
// Every request that open() took ends in exactly one closed(). Main thread.
#pragma once

#include <sixteen/sample-menu.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace plugin::clap
{
class Instance;

class SampleMenu
{
public:
    struct Request
    {
        std::string label, current;     // what the file is for; the file it has ("" = none)
        std::vector<std::string> types; // file types it reads, lower case without the dot; empty = every one
    };

    explicit SampleMenu(const Instance& owner) noexcept : owner_(owner) {}

    // The page that can open the menu is shown (true) or left. A request nobody has taken ends with it.
    void offer(bool on) noexcept;
    bool open(const sixteen_sample_request_t* request); // the plug-in's call
    std::optional<Request> take();                      // the request made since the last call: its menu opens
    bool isOpen() const noexcept { return state_ == State::Open; }
    // The player loads `path`. False: not taken, `why` = the plug-in's reason ("" = it gave none).
    bool load(const std::string& path, std::string& why);
    void close() noexcept; // the menu closed, or never opened

private:
    enum class State : std::uint8_t { Idle, Asked, Open };
    const sixteen_plugin_sample_menu_t* extension() const noexcept;

    const Instance& owner_;
    Request request_;
    std::uint32_t target_ = 0;
    State state_ = State::Idle;
    bool offered_ = false;
};
} // namespace plugin::clap
