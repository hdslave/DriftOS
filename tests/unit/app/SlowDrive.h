// A drive that stops answering, for as long as a test wants: the calls that wait for a medium are held up in every thread
// but the test's own, which must not make any while a render runs (they are counted). Linux only: elsewhere nothing is held.
#pragma once

namespace slowdrive
{
enum class What
{
    Everything, // writes too
    Syncs       // only what waits until data is on the medium, or a file has its name
};

class Hold
{
public:
    explicit Hold(What what = What::Everything); // the calling thread is the test's own
    ~Hold();
    Hold(const Hold&) = delete;
    Hold& operator= (const Hold&) = delete;

    void release();             // it answers again; the test's own thread is still watched
    static int waiting();       // threads held up now
    static int ownCalls();      // made by the test's own thread since
    static bool works() noexcept;
};
} // namespace slowdrive
