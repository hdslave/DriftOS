// A test's hold on every worker thread: what is queued meanwhile starts after release(), so that something can happen
// first (a stick pulled between a command and its work).
#pragma once

#include "services/library/Workers.h"

#include <future>

class HeldWorkers
{
public:
    explicit HeldWorkers(services::library::Workers& workers)
    {
        for (int i = 0; i < workers.threads(); ++i)
            workers.run([gate = gate_] { gate.wait(); });
    }
    HeldWorkers(const HeldWorkers&) = delete;
    HeldWorkers& operator=(const HeldWorkers&) = delete;
    ~HeldWorkers() { release(); }
    void release()
    {
        if (held_)
            open_.set_value();
        held_ = false;
    }

private:
    std::promise<void> open_;
    std::shared_future<void> gate_ {open_.get_future()};
    bool held_ = true;
};
