// Ableton Link network session and application transport bridge. Message thread only.
#pragma once

#include <memory>
#include <optional>

namespace app
{
class EngineHost;

class LinkSync
{
public:
    LinkSync(EngineHost&, double tempo);
    ~LinkSync();

    void frame(double tempo, bool startStop);

private:
    struct Session;
    EngineHost& engine_;
    std::unique_ptr<Session> session_;
    double projectTempo_;
    bool startStop_ = false;
    bool sessionPlaying_ = false;
    bool enginePlaying_ = false;
    std::optional<bool> expectedPlaying_;
};
} // namespace app
