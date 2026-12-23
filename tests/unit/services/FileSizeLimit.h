// While it lives, no file this process writes grows past `bytes`: a disk that fills part-way through a save, also when
// the tests run as root. The system's reason is EFBIG. Test reports are files too: keep the CHECKs outside.
#pragma once

#include <csignal>
#include <stdexcept>
#include <sys/resource.h>

class FileSizeLimit
{
public:
    explicit FileSizeLimit(rlim_t bytes) : handler_(std::signal(SIGXFSZ, SIG_IGN))
    {
        ::getrlimit(RLIMIT_FSIZE, &before_);
        const rlimit limit {bytes, before_.rlim_max};
        if (::setrlimit(RLIMIT_FSIZE, &limit) != 0)
            throw std::runtime_error("cannot limit the file size");
    }
    ~FileSizeLimit()
    {
        ::setrlimit(RLIMIT_FSIZE, &before_);
        std::signal(SIGXFSZ, handler_);
    }
    FileSizeLimit(const FileSizeLimit&) = delete;
    FileSizeLimit& operator= (const FileSizeLimit&) = delete;

private:
    void (*handler_)(int);
    rlimit before_ {};
};
