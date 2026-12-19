#pragma once

#include "base/Names.h"
#include "gui/core/Popup.h"

#include <string>
#include <string_view>

namespace gui::popups
{
// Leave room for the extension, collision suffix and AtomicWriter's staging directory on FAT and Linux.
inline std::string sampleNameError(std::string_view text)
{
    if (const auto error = base::validateName(text))
        return std::string(*error);
    return text.size() > 216 ? "Shorten the file name" : "";
}

inline DialogRequest sampleName(std::string title, std::string suggested)
{
    for (char& c : suggested)
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f ||
            std::string_view("/\\:*?\"<>|").find(c) != std::string_view::npos)
            c = '_';
    suggested.erase(0, suggested.find_first_not_of(" ."));
    std::size_t count = 0, end = 0;
    while (end < suggested.size() && end < 216)
    {
        if ((static_cast<unsigned char>(suggested[end]) & 0xc0u) != 0x80u && ++count > 60)
            break;
        ++end;
    }
    while (end < suggested.size() && end > 0 && (static_cast<unsigned char>(suggested[end]) & 0xc0u) == 0x80u)
        --end;
    suggested.resize(end);
    suggested.erase(suggested.find_last_not_of(" .") + 1);
    DialogRequest request;
    request.title = std::move(title);
    request.prompt = "Sample name";
    request.text = sampleNameError(suggested).empty() ? suggested : "SAMPLE";
    request.buttons = {{"CANCEL"}, {"SAVE", ButtonStyle::Primary}};
    request.validate = sampleNameError;
    return request;
}
} // namespace gui::popups
