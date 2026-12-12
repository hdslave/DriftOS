// driftos entry point: settings from the command line, then app::run (plan §14); or the CLAP probe process.
#include "app/Bootstrap.h"
#include "app/Settings.h"
#include "base/os/Process.h"
#include "base/os/WiredLease.h"
#include "platform/shared/system/SharedFolder.h"
#include "plugin/scan/Probe.h"
#include "plugin/scan/ScanTool.h"

#include <cstdio>
#include <span>
#include <string_view>

int main(int argc, char** argv)
{
#if defined(APP_PLATFORM_imx6)
    if (argc == 2 && base::os::isLeaseEvent(argv[0], argv[1]))
        return base::os::leaseEvent(argv[1]);
#endif
    // The CLAP scanner's probe process (plugin/scan): load one plug-in binary in isolation, report, exit.
    if (argc > 1 && std::string_view(argv[1]) == plugin::scan::kProbeFlag)
        return plugin::scan::probeMain(std::span<const char* const>(argv + 2, static_cast<std::size_t>(argc - 2)));
    if (argc > 1 && std::string_view(argv[1]) == plugin::scan::kScanFlag)
    {
        const std::span<const char* const> args(argv + 2, static_cast<std::size_t>(argc - 2));
#if defined(APP_PLATFORM_imx6)
        return plugin::scan::scanMain(args, platform::shared::unitSharedFolder(base::os::environment("BOOTMENU_STICK")));
#else
        return plugin::scan::scanMain(args, {});
#endif
    }
    auto settings = app::parseCommandLine(std::span<const char* const>(argv + 1, static_cast<std::size_t>(argc - 1)));
    if (! settings)
    {
        std::fprintf(stderr, "driftos: %s: %s\n%s", settings.error().message.c_str(), settings.error().detail.c_str(),
                     app::usage());
        return 2;
    }
    return app::run(std::move(settings.value()));
}
