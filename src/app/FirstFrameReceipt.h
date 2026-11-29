// The boot menu's first-frame receipt (tools/launch-transition/README.md; the app-info note's FRM1 flag,
// tools/gen/gen_app_info.py): a launcher that plays a transition while the program starts passes a fresh absolute path
// in BOOTMENU_FRAME_READY and keeps its picture over the screen until that file exists. The program creates it once,
// when its UI loop has presented the first frame (app::Loop's first-frame hook), so the launcher never uncovers an
// empty or half-built screen. Unset, empty or relative: no launcher waits, nothing is written. Message thread.
#pragma once

#include <string>

namespace app
{
class FirstFrameReceipt
{
public:
    static constexpr const char* kVariable = "BOOTMENU_FRAME_READY";

    explicit FirstFrameReceipt(std::string path);

    bool wanted() const noexcept { return wanted_; }
    // The first frame is on the screen: the first call creates the file (its folder must exist). True once it exists;
    // a failure is logged and not tried again (the launcher's transition ends when the program exits).
    bool send();
    bool sent() const noexcept { return sent_; }

private:
    std::string path_;
    bool wanted_ = false;
    bool tried_ = false, sent_ = false;
};
} // namespace app
