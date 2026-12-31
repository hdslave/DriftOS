#include "plugin/clap/SampleMenu.h"

#include "plugin/clap/Instance.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <string_view>
#include <utility>

namespace plugin::clap
{
namespace
{
// "wav;AIF" as {"wav", "aif"}.
std::vector<std::string> typeList(const char* text)
{
    std::vector<std::string> types;
    for (std::string_view rest = text != nullptr ? text : ""; ! rest.empty();)
    {
        const auto end = std::min(rest.find(';'), rest.size());
        std::string type;
        for (const char c : rest.substr(0, end))
            if (c != '.' && c != ' ')
                type += c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
        if (! type.empty())
            types.push_back(std::move(type));
        rest.remove_prefix(std::min(end + 1, rest.size()));
    }
    return types;
}
} // namespace

const sixteen_plugin_sample_menu_t* SampleMenu::extension() const noexcept
{
    const auto* e = static_cast<const sixteen_plugin_sample_menu_t*>(owner_.extension(SIXTEEN_EXT_SAMPLE_MENU));
    return e != nullptr && e->struct_size >= sizeof(*e) && e->version >= SIXTEEN_SAMPLE_MENU_VERSION && e->load != nullptr
               ? e
               : nullptr;
}

void SampleMenu::offer(bool on) noexcept
{
    offered_ = on;
    if (! on && state_ == State::Asked)
        close();
}

bool SampleMenu::open(const sixteen_sample_request_t* request)
{
    if (! offered_ || state_ != State::Idle || request == nullptr || request->struct_size < sizeof(*request) ||
        request->version < SIXTEEN_SAMPLE_MENU_VERSION || extension() == nullptr)
        return false;
    request_.label = request->label != nullptr ? request->label : "";
    request_.current = request->current != nullptr ? request->current : "";
    request_.types = typeList(request->types);
    target_ = request->target;
    state_ = State::Asked;
    return true;
}

std::optional<SampleMenu::Request> SampleMenu::take()
{
    if (state_ != State::Asked)
        return {};
    state_ = State::Open;
    return std::move(request_);
}

bool SampleMenu::load(const std::string& path, std::string& why)
{
    why.clear();
    const auto* e = extension();
    if (state_ != State::Open || e == nullptr)
        return false;
    std::array<char, 128> reason {};
    const bool taken = e->load(owner_.plugin(), target_, path.c_str(), reason.data(),
                               static_cast<std::uint32_t>(reason.size()));
    reason.back() = 0;
    if (taken)
        owner_.fileChosen(path);
    else
        why = reason.data();
    return taken;
}

void SampleMenu::close() noexcept
{
    if (state_ == State::Idle)
        return;
    state_ = State::Idle;
    if (const auto* e = extension(); e != nullptr && e->closed != nullptr)
        e->closed(owner_.plugin(), target_);
}
} // namespace plugin::clap
