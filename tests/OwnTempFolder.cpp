// Gives every test program a temporary folder of its own and removes it at the end. The programs run side by side
// (ctest -j, the parts of tools/quick-tests.py and scripts/armel-check.sh), and on a desktop the app keeps its temporary
// files in one folder, "driftos", for all.
#include <catch_amalgamated.hpp>

#include "base/os/Process.h"

#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>

namespace
{
class OwnTempFolder final : public Catch::EventListenerBase
{
public:
    using Catch::EventListenerBase::EventListenerBase;
    void testRunStarting(const Catch::TestRunInfo& /*info*/) override
    {
        folder_ = std::filesystem::temp_directory_path() / ("drift-tests-" + std::to_string(base::os::processId()));
        std::error_code ec;
        std::filesystem::remove_all(folder_, ec); // of a killed program that had this number
        std::filesystem::create_directories(folder_);
        ::setenv("TMPDIR", folder_.c_str(), 1);
    }
    void testRunEnded(const Catch::TestRunStats& /*stats*/) override
    {
        std::error_code ec;
        std::filesystem::remove_all(folder_, ec);
    }

private:
    std::filesystem::path folder_;
};
} // namespace

CATCH_REGISTER_LISTENER(OwnTempFolder)
